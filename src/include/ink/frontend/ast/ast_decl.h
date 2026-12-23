#ifndef INK_FRONTEND_AST_AST_DECL_H
#define INK_FRONTEND_AST_AST_DECL_H

#include "ink/core/source/source_id.h"
#include "ink/frontend/ast/ast_common.h"

#include <cstdint>
#include <span>
#include <string_view>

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
            constexpr VarDecl(DeclSlotKind Slot, DeclModifiers Modifiers, MutabilityKind Mutability, std::span<const VarBinding> Bindings, core::SourceId IntroducerSource, core::SourceRange IntroducerSpan, std::uint32_t DeclarationTokenOrdinal, core::SourceRange Span) noexcept
                : Decl(DeclKind::Var, Span),
                  Slot(Slot),
                  Modifiers(Modifiers),
                  Mutability(Mutability),
                  Bindings(Bindings),
                  IntroducerSource(IntroducerSource),
                  IntroducerSpan(IntroducerSpan),
                  DeclarationTokenOrdinal(DeclarationTokenOrdinal)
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
            core::SourceId IntroducerSource;
            core::SourceRange IntroducerSpan;
            std::uint32_t DeclarationTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
    };

    class FuncDecl final : public Decl
    {
        public:
            constexpr FuncDecl(DeclSlotKind Slot, DeclModifiers Modifiers, TypeNode* ExplicitInterfaceQualifier, DeclName Name, bool HasSelfParam, SelfParam Receiver, ParamList Params, TypeNode* ReturnType, BlockStmt* Body, core::SourceId IntroducerSource, core::SourceRange IntroducerSpan, std::uint32_t KeywordTokenOrdinal, core::SourceRange Span) noexcept
                : Decl(DeclKind::Func, Span),
                  Slot(Slot),
                  Modifiers(Modifiers),
                  ExplicitInterfaceQualifier(ExplicitInterfaceQualifier),
                  Name(Name),
                  HasSelfParam(HasSelfParam),
                  Receiver(Receiver),
                  Params(Params),
                  ReturnType(ReturnType),
                  Body(Body),
                  IntroducerSource(IntroducerSource),
                  IntroducerSpan(IntroducerSpan),
                  KeywordTokenOrdinal(KeywordTokenOrdinal)
            {
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == DeclKind::Func;
            }

            DeclSlotKind Slot = DeclSlotKind::TopLevel;
            DeclModifiers Modifiers;
            TypeNode* ExplicitInterfaceQualifier = nullptr;
            DeclName Name;
            bool HasSelfParam = false;
            SelfParam Receiver;
            ParamList Params;
            TypeNode* ReturnType = nullptr;
            BlockStmt* Body = nullptr;
            core::SourceId IntroducerSource;
            core::SourceRange IntroducerSpan;
            std::uint32_t KeywordTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
    };

    class CompositeTypeDecl final : public Decl
    {
        public:
            constexpr CompositeTypeDecl(DeclSlotKind Slot, DeclModifiers Modifiers, CompositeTypeKind TypeKind, DeclName Name, std::span<const BaseItem> Bases, bool HasBody, std::span<Decl* const> Members, core::SourceId IntroducerSource, core::SourceRange IntroducerSpan, std::uint32_t KeywordTokenOrdinal, core::SourceRange Span) noexcept
                : Decl(DeclKind::CompositeType, Span),
                  Slot(Slot),
                  Modifiers(Modifiers),
                  TypeKind(TypeKind),
                  Name(Name),
                  Bases(Bases),
                  HasBody(HasBody),
                  Members(Members),
                  IntroducerSource(IntroducerSource),
                  IntroducerSpan(IntroducerSpan),
                  KeywordTokenOrdinal(KeywordTokenOrdinal)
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
            std::span<const BaseItem> Bases;
            bool HasBody = false;
            std::span<Decl* const> Members;
            core::SourceId IntroducerSource;
            core::SourceRange IntroducerSpan;
            std::uint32_t KeywordTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
    };

    class EnumCaseDecl final : public Decl
    {
        public:
            constexpr EnumCaseDecl(std::span<const Attribute> Attributes, std::span<const EnumVariant> Variants, core::SourceId IntroducerSource, core::SourceRange IntroducerSpan, std::uint32_t DeclarationTokenOrdinal, core::SourceRange Span) noexcept
                : Decl(DeclKind::EnumCase, Span),
                  Attributes(Attributes),
                  Variants(Variants),
                  IntroducerSource(IntroducerSource),
                  IntroducerSpan(IntroducerSpan),
                  DeclarationTokenOrdinal(DeclarationTokenOrdinal)
            {
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == DeclKind::EnumCase;
            }

            std::span<const Attribute> Attributes;
            std::span<const EnumVariant> Variants;
            core::SourceId IntroducerSource;
            core::SourceRange IntroducerSpan;
            std::uint32_t DeclarationTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
    };

    class InterfaceDecl final : public Decl
    {
        public:
            constexpr InterfaceDecl(DeclSlotKind Slot, DeclModifiers Modifiers, DeclName Name, std::span<const BaseItem> Bases, std::span<Decl* const> Members, core::SourceId IntroducerSource, core::SourceRange IntroducerSpan, std::uint32_t KeywordTokenOrdinal, core::SourceRange Span) noexcept
                : Decl(DeclKind::Interface, Span),
                  Slot(Slot),
                  Modifiers(Modifiers),
                  Name(Name),
                  Bases(Bases),
                  Members(Members),
                  IntroducerSource(IntroducerSource),
                  IntroducerSpan(IntroducerSpan),
                  KeywordTokenOrdinal(KeywordTokenOrdinal)
            {
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == DeclKind::Interface;
            }

            DeclSlotKind Slot = DeclSlotKind::TopLevel;
            DeclModifiers Modifiers;
            DeclName Name;
            std::span<const BaseItem> Bases;
            std::span<Decl* const> Members;
            core::SourceId IntroducerSource;
            core::SourceRange IntroducerSpan;
            std::uint32_t KeywordTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
    };

    class TypeAliasDecl final : public Decl
    {
        public:
            constexpr TypeAliasDecl(DeclSlotKind Slot, DeclModifiers Modifiers, DeclName Name, Expr* AliasedExpr, core::SourceId IntroducerSource, core::SourceRange IntroducerSpan, std::uint32_t KeywordTokenOrdinal, core::SourceRange Span) noexcept
                : Decl(DeclKind::TypeAlias, Span),
                  Slot(Slot),
                  Modifiers(Modifiers),
                  Name(Name),
                  AliasedExpr(AliasedExpr),
                  IntroducerSource(IntroducerSource),
                  IntroducerSpan(IntroducerSpan),
                  KeywordTokenOrdinal(KeywordTokenOrdinal)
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
            core::SourceId IntroducerSource;
            core::SourceRange IntroducerSpan;
            std::uint32_t KeywordTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
    };

    class ExtendDecl final : public Decl
    {
        public:
            constexpr ExtendDecl(DeclModifiers Modifiers, TypeNode* TargetType, std::span<Decl* const> Members, core::SourceId IntroducerSource, core::SourceRange IntroducerSpan, std::uint32_t KeywordTokenOrdinal, core::SourceRange Span) noexcept
                : Decl(DeclKind::Extend, Span),
                  Modifiers(Modifiers),
                  TargetType(TargetType),
                  Members(Members),
                  IntroducerSource(IntroducerSource),
                  IntroducerSpan(IntroducerSpan),
                  KeywordTokenOrdinal(KeywordTokenOrdinal)
            {
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == DeclKind::Extend;
            }

            DeclModifiers Modifiers;
            TypeNode* TargetType = nullptr;
            std::span<Decl* const> Members;
            core::SourceId IntroducerSource;
            core::SourceRange IntroducerSpan;
            std::uint32_t KeywordTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
    };

    class AttributeDecl final : public Decl
    {
        public:
            constexpr AttributeDecl(DeclModifiers Modifiers, std::span<const MetaOption> Options, DeclName Name, bool HasParams, ParamList Params, core::SourceId IntroducerSource, core::SourceRange IntroducerSpan, std::uint32_t KeywordTokenOrdinal, core::SourceRange Span) noexcept
                : Decl(DeclKind::Attribute, Span),
                  Modifiers(Modifiers),
                  Options(Options),
                  Name(Name),
                  HasParams(HasParams),
                  Params(Params),
                  IntroducerSource(IntroducerSource),
                  IntroducerSpan(IntroducerSpan),
                  KeywordTokenOrdinal(KeywordTokenOrdinal)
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
            core::SourceId IntroducerSource;
            core::SourceRange IntroducerSpan;
            std::uint32_t KeywordTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
    };

    class DecoratorDecl final : public Decl
    {
        public:
            constexpr DecoratorDecl(DeclModifiers Modifiers, std::span<const MetaOption> Options, DeclName Name, ParamList Params, TypeNode* ReturnType, BlockStmt* Body, core::SourceId IntroducerSource, core::SourceRange IntroducerSpan, std::uint32_t KeywordTokenOrdinal, core::SourceRange Span) noexcept
                : Decl(DeclKind::Decorator, Span),
                  Modifiers(Modifiers),
                  Options(Options),
                  Name(Name),
                  Params(Params),
                  ReturnType(ReturnType),
                  Body(Body),
                  IntroducerSource(IntroducerSource),
                  IntroducerSpan(IntroducerSpan),
                  KeywordTokenOrdinal(KeywordTokenOrdinal)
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
            core::SourceId IntroducerSource;
            core::SourceRange IntroducerSpan;
            std::uint32_t KeywordTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
    };

    struct DeclSpliceBranch
    {
            bool IsSpliceDecl = false;
            std::span<Decl* const> Decls;
            SpliceDecl* Splice = nullptr;
            core::SourceRange Span;
    };

    struct ComptimeDeclElifBranch
    {
            Expr* Condition = nullptr;
            DeclSpliceBranch Branch;
            core::SourceRange Span;
    };

    enum class ComptimeDeclElseKind : std::uint8_t
    {
        None,
        Branch,
    };

    struct ComptimeDeclElse
    {
            ComptimeDeclElseKind Kind = ComptimeDeclElseKind::None;
            DeclSpliceBranch Branch;
    };

    class ComptimeDeclIf final : public Decl
    {
        public:
            constexpr ComptimeDeclIf(DeclSlotKind Slot, std::span<const Attribute> Attributes, Expr* Condition, DeclSpliceBranch ThenBranch, std::span<const ComptimeDeclElifBranch> ElifBranches, ComptimeDeclElse ElseBranch, core::SourceRange Span) noexcept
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
            Expr* Condition = nullptr;
            DeclSpliceBranch ThenBranch;
            std::span<const ComptimeDeclElifBranch> ElifBranches;
            ComptimeDeclElse ElseBranch;
    };

    class ComptimeDeclFor final : public Decl
    {
        public:
            constexpr ComptimeDeclFor(DeclSlotKind Slot, std::span<const Attribute> Attributes, ForHeader Header, DeclSpliceBranch Body, std::uint32_t KeywordTokenOrdinal, core::SourceRange Span, DeclName Label = {}) noexcept
                : Decl(DeclKind::ComptimeFor, Span),
                  Slot(Slot),
                  Attributes(Attributes),
                  Header(Header),
                  Body(Body),
                  Label(Label),
                  KeywordTokenOrdinal(KeywordTokenOrdinal)
            {
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == DeclKind::ComptimeFor;
            }

            DeclSlotKind Slot = DeclSlotKind::TopLevel;
            std::span<const Attribute> Attributes;
            ForHeader Header;
            DeclSpliceBranch Body;
            DeclName Label;
            std::uint32_t KeywordTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
    };

    class ComptimeBlockDecl final : public Decl
    {
        public:
            constexpr ComptimeBlockDecl(DeclSlotKind Slot, std::span<const Attribute> Attributes, BlockStmt* Body, core::SourceRange Span) noexcept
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
            BlockStmt* Body = nullptr;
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
            constexpr SpliceDecl(DeclSlotKind Slot, std::span<const Attribute> Attributes, SpliceExpr* Splice, bool IsPackExpansion, std::uint32_t KeywordTokenOrdinal, core::SourceRange Span) noexcept
                : Decl(DeclKind::Splice, Span),
                  Slot(Slot),
                  Attributes(Attributes),
                  Splice(Splice),
                  IsPackExpansion(IsPackExpansion),
                  KeywordTokenOrdinal(KeywordTokenOrdinal)
            {
            }

            static constexpr bool classof(const Decl* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == DeclKind::Splice;
            }

            DeclSlotKind Slot = DeclSlotKind::TopLevel;
            std::span<const Attribute> Attributes;
            SpliceExpr* Splice = nullptr;
            bool IsPackExpansion = false;
            std::uint32_t KeywordTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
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
