#ifndef INK_FRONTEND_AST_AST_DECL_H
#define INK_FRONTEND_AST_AST_DECL_H

#include "ink/core/source/source_id.h"
#include "ink/frontend/ast/ast_common.h"

#include <cstdint>
#include <span>
#include <string_view>

namespace ink::frontend::ast
{
    class ComptimeDeclIf;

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

        protected:
            constexpr Decl(DeclKind Kind, core::SourceRange Span) noexcept
                : Kind(Kind),
                  Span(Span)
            {
            }

            ~Decl() = default;

        private:
            DeclKind Kind;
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
                  Attributes(Attributes),
                  RelativeDepth(RelativeDepth),
                  RelativePrefixSpan(RelativePrefixSpan),
                  ModulePath(ModulePath),
                  IsWildcard(IsWildcard),
                  Items(Items)
            {
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == DeclKind::FromImport;
            }

            std::span<const Attribute> Attributes;
            std::uint32_t RelativeDepth = 0;
            core::SourceRange RelativePrefixSpan;
            DottedName ModulePath;
            bool IsWildcard = false;
            std::span<const ImportAsName> Items;
    };

    class VarDecl final : public Decl
    {
        public:
            constexpr VarDecl(DeclSlotKind Slot, DeclModifiers Modifiers, MutabilityKind Mutability, std::span<const VarBinding> Bindings, core::SourceRange Span) noexcept
                : Decl(DeclKind::Var, Span),
                  Slot(Slot),
                  Modifiers(Modifiers),
                  Mutability(Mutability),
                  Bindings(Bindings)
            {
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == DeclKind::Var;
            }

            DeclSlotKind Slot = DeclSlotKind::TopLevel;
            DeclModifiers Modifiers;
            MutabilityKind Mutability = MutabilityKind::Var;
            std::span<const VarBinding> Bindings;
    };

    class FuncDecl final : public Decl
    {
        public:
            constexpr FuncDecl(DeclSlotKind Slot, DeclModifiers Modifiers, DeclName Name, bool HasSelfParam, SelfParam Receiver, ParamList Params, TypeNode* ReturnType, BlockStmt* Body, core::SourceRange Span) noexcept
                : Decl(DeclKind::Func, Span),
                  Slot(Slot),
                  Modifiers(Modifiers),
                  Name(Name),
                  HasSelfParam(HasSelfParam),
                  Receiver(Receiver),
                  Params(Params),
                  ReturnType(ReturnType),
                  Body(Body)
            {
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == DeclKind::Func;
            }

            DeclSlotKind Slot = DeclSlotKind::TopLevel;
            DeclModifiers Modifiers;
            DeclName Name;
            bool HasSelfParam = false;
            SelfParam Receiver;
            ParamList Params;
            TypeNode* ReturnType = nullptr;
            BlockStmt* Body = nullptr;
    };

    class CompositeTypeDecl final : public Decl
    {
        public:
            constexpr CompositeTypeDecl(DeclSlotKind Slot, DeclModifiers Modifiers, CompositeTypeKind TypeKind, DeclName Name, std::span<const BaseType> Bases, bool HasBody, std::span<Decl* const> Members, core::SourceRange Span) noexcept
                : Decl(DeclKind::CompositeType, Span),
                  Slot(Slot),
                  Modifiers(Modifiers),
                  TypeKind(TypeKind),
                  Name(Name),
                  Bases(Bases),
                  HasBody(HasBody),
                  Members(Members)
            {
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == DeclKind::CompositeType;
            }

            DeclSlotKind Slot = DeclSlotKind::TopLevel;
            DeclModifiers Modifiers;
            CompositeTypeKind TypeKind = CompositeTypeKind::Struct;
            DeclName Name;
            std::span<const BaseType> Bases;
            bool HasBody = false;
            std::span<Decl* const> Members;
    };

    class EnumCaseDecl final : public Decl
    {
        public:
            constexpr EnumCaseDecl(std::span<const Attribute> Attributes, std::span<const EnumVariant> Variants, core::SourceRange Span) noexcept
                : Decl(DeclKind::EnumCase, Span),
                  Attributes(Attributes),
                  Variants(Variants)
            {
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == DeclKind::EnumCase;
            }

            std::span<const Attribute> Attributes;
            std::span<const EnumVariant> Variants;
    };

    class InterfaceDecl final : public Decl
    {
        public:
            constexpr InterfaceDecl(DeclSlotKind Slot, DeclModifiers Modifiers, DeclName Name, std::span<const BaseType> Bases, std::span<Decl* const> Members, core::SourceRange Span) noexcept
                : Decl(DeclKind::Interface, Span),
                  Slot(Slot),
                  Modifiers(Modifiers),
                  Name(Name),
                  Bases(Bases),
                  Members(Members)
            {
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == DeclKind::Interface;
            }

            DeclSlotKind Slot = DeclSlotKind::TopLevel;
            DeclModifiers Modifiers;
            DeclName Name;
            std::span<const BaseType> Bases;
            std::span<Decl* const> Members;
    };

    class TypeAliasDecl final : public Decl
    {
        public:
            constexpr TypeAliasDecl(DeclSlotKind Slot, DeclModifiers Modifiers, DeclName Name, Expr* AliasedExpr, core::SourceRange Span) noexcept
                : Decl(DeclKind::TypeAlias, Span),
                  Slot(Slot),
                  Modifiers(Modifiers),
                  Name(Name),
                  AliasedExpr(AliasedExpr)
            {
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == DeclKind::TypeAlias;
            }

            DeclSlotKind Slot = DeclSlotKind::TopLevel;
            DeclModifiers Modifiers;
            DeclName Name;
            Expr* AliasedExpr = nullptr;
    };

    class InterfaceAssocTypeDecl final : public Decl
    {
        public:
            constexpr InterfaceAssocTypeDecl(DeclModifiers Modifiers, DeclName Name, std::span<const BaseType> Bases, WhereClause* TrailingWhere, Expr* DefaultExpr, core::SourceRange Span) noexcept
                : Decl(DeclKind::InterfaceAssocType, Span),
                  Modifiers(Modifiers),
                  Name(Name),
                  Bases(Bases),
                  TrailingWhere(TrailingWhere),
                  DefaultExpr(DefaultExpr)
            {
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == DeclKind::InterfaceAssocType;
            }

            DeclModifiers Modifiers;
            DeclName Name;
            std::span<const BaseType> Bases;
            WhereClause* TrailingWhere = nullptr;
            Expr* DefaultExpr = nullptr;
    };

    class AssocTypeBindingDecl final : public Decl
    {
        public:
            constexpr AssocTypeBindingDecl(DeclModifiers Modifiers, DeclName Name, Expr* TargetExpr, core::SourceRange Span) noexcept
                : Decl(DeclKind::AssocTypeBinding, Span),
                  Modifiers(Modifiers),
                  Name(Name),
                  TargetExpr(TargetExpr)
            {
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == DeclKind::AssocTypeBinding;
            }

            DeclModifiers Modifiers;
            DeclName Name;
            Expr* TargetExpr = nullptr;
    };

    class ExtendDecl final : public Decl
    {
        public:
            constexpr ExtendDecl(DeclModifiers Modifiers, TypeNode* TargetType, std::span<const BaseType> Bases, std::span<Decl* const> Members, core::SourceRange Span) noexcept
                : Decl(DeclKind::Extend, Span),
                  Modifiers(Modifiers),
                  TargetType(TargetType),
                  Bases(Bases),
                  Members(Members)
            {
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == DeclKind::Extend;
            }

            DeclModifiers Modifiers;
            TypeNode* TargetType = nullptr;
            std::span<const BaseType> Bases;
            std::span<Decl* const> Members;
    };

    class AttributeDecl final : public Decl
    {
        public:
            constexpr AttributeDecl(DeclModifiers Modifiers, std::span<const MetaOption> Options, DeclName Name, bool HasParams, ParamList Params, core::SourceRange Span) noexcept
                : Decl(DeclKind::Attribute, Span),
                  Modifiers(Modifiers),
                  Options(Options),
                  Name(Name),
                  HasParams(HasParams),
                  Params(Params)
            {
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == DeclKind::Attribute;
            }

            DeclModifiers Modifiers;
            std::span<const MetaOption> Options;
            DeclName Name;
            bool HasParams = false;
            ParamList Params;
    };

    class DecoratorDecl final : public Decl
    {
        public:
            constexpr DecoratorDecl(DeclModifiers Modifiers, std::span<const MetaOption> Options, DeclName Name, ParamList Params, TypeNode* ReturnType, BlockStmt* Body, core::SourceRange Span) noexcept
                : Decl(DeclKind::Decorator, Span),
                  Modifiers(Modifiers),
                  Options(Options),
                  Name(Name),
                  Params(Params),
                  ReturnType(ReturnType),
                  Body(Body)
            {
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == DeclKind::Decorator;
            }

            DeclModifiers Modifiers;
            std::span<const MetaOption> Options;
            DeclName Name;
            ParamList Params;
            TypeNode* ReturnType = nullptr;
            BlockStmt* Body = nullptr;
    };

    struct DeclSpliceBranch
    {
            bool IsSpliceDecl = false;
            std::span<Decl* const> Decls;
            SpliceDecl* Splice = nullptr;
            core::SourceRange Span;
    };

    enum class ComptimeDeclElseKind : std::uint8_t
    {
        None,
        ComptimeIf,
        Branch,
    };

    struct ComptimeDeclElse
    {
            ComptimeDeclElseKind Kind = ComptimeDeclElseKind::None;
            ComptimeDeclIf* ComptimeIf = nullptr;
            DeclSpliceBranch Branch;
    };

    class ComptimeDeclIf final : public Decl
    {
        public:
            constexpr ComptimeDeclIf(DeclSlotKind Slot, Expr* Condition, DeclSpliceBranch ThenBranch, ComptimeDeclElse ElseBranch, core::SourceRange Span) noexcept
                : Decl(DeclKind::ComptimeIf, Span),
                  Slot(Slot),
                  Condition(Condition),
                  ThenBranch(ThenBranch),
                  ElseBranch(ElseBranch)
            {
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == DeclKind::ComptimeIf;
            }

            DeclSlotKind Slot = DeclSlotKind::TopLevel;
            Expr* Condition = nullptr;
            DeclSpliceBranch ThenBranch;
            ComptimeDeclElse ElseBranch;
    };

    struct ComptimeDeclMatchArm
    {
            bool IsSplice = false;
            SpliceDecl* Splice = nullptr;
            Pattern* Pat = nullptr;
            Expr* Guard = nullptr;
            DeclSpliceBranch Body;
            core::SourceRange Span;
    };

    class ComptimeDeclMatch final : public Decl
    {
        public:
            constexpr ComptimeDeclMatch(DeclSlotKind Slot, Expr* Scrutinee, std::span<const ComptimeDeclMatchArm> Arms, core::SourceRange Span) noexcept
                : Decl(DeclKind::ComptimeMatch, Span),
                  Slot(Slot),
                  Scrutinee(Scrutinee),
                  Arms(Arms)
            {
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == DeclKind::ComptimeMatch;
            }

            DeclSlotKind Slot = DeclSlotKind::TopLevel;
            Expr* Scrutinee = nullptr;
            std::span<const ComptimeDeclMatchArm> Arms;
    };

    class ComptimeDeclFor final : public Decl
    {
        public:
            constexpr ComptimeDeclFor(DeclSlotKind Slot, ForHeader Header, DeclSpliceBranch Body, core::SourceRange Span, core::Name Label = core::NAME_None, core::SourceRange LabelSpan = {}) noexcept
                : Decl(DeclKind::ComptimeFor, Span),
                  Slot(Slot),
                  Header(Header),
                  Body(Body),
                  Label(Label),
                  LabelSpan(LabelSpan)
            {
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == DeclKind::ComptimeFor;
            }

            DeclSlotKind Slot = DeclSlotKind::TopLevel;
            ForHeader Header;
            DeclSpliceBranch Body;
            core::Name Label = core::NAME_None;
            core::SourceRange LabelSpan;
    };

    class ComptimeBlockDecl final : public Decl
    {
        public:
            constexpr ComptimeBlockDecl(DeclSlotKind Slot, BlockStmt* Body, core::SourceRange Span) noexcept
                : Decl(DeclKind::ComptimeBlock, Span),
                  Slot(Slot),
                  Body(Body)
            {
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == DeclKind::ComptimeBlock;
            }

            DeclSlotKind Slot = DeclSlotKind::TopLevel;
            BlockStmt* Body = nullptr;
    };

    class ComptimeBreakDecl final : public Decl
    {
        public:
            constexpr ComptimeBreakDecl(DeclSlotKind Slot, core::Name Label, core::SourceRange LabelSpan, core::SourceRange Span) noexcept
                : Decl(DeclKind::ComptimeBreak, Span),
                  Slot(Slot),
                  Label(Label),
                  LabelSpan(LabelSpan)
            {
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == DeclKind::ComptimeBreak;
            }

            DeclSlotKind Slot = DeclSlotKind::TopLevel;
            core::Name Label = core::NAME_None;
            core::SourceRange LabelSpan;
    };

    class ComptimeContinueDecl final : public Decl
    {
        public:
            constexpr ComptimeContinueDecl(DeclSlotKind Slot, core::Name Label, core::SourceRange LabelSpan, core::SourceRange Span) noexcept
                : Decl(DeclKind::ComptimeContinue, Span),
                  Slot(Slot),
                  Label(Label),
                  LabelSpan(LabelSpan)
            {
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == DeclKind::ComptimeContinue;
            }

            DeclSlotKind Slot = DeclSlotKind::TopLevel;
            core::Name Label = core::NAME_None;
            core::SourceRange LabelSpan;
    };

    class SpliceDecl final : public Decl
    {
        public:
            constexpr SpliceDecl(DeclSlotKind Slot, SpliceExpr* Splice, core::SourceRange Span) noexcept
                : Decl(DeclKind::Splice, Span),
                  Slot(Slot),
                  Splice(Splice)
            {
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == DeclKind::Splice;
            }

            DeclSlotKind Slot = DeclSlotKind::TopLevel;
            SpliceExpr* Splice = nullptr;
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
            std::span<Decl* const> Items;
            core::SourceRange Span;
    };
} // namespace ink::frontend::ast

#endif
