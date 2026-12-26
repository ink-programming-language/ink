#ifndef INK_FRONTEND_AST_AST_STMT_H
#define INK_FRONTEND_AST_AST_STMT_H

#include "ink/frontend/ast/ast_common.h"

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>
#include <variant>

namespace ink::frontend::ast
{
    enum class StmtKind : std::uint8_t
    {
#define INK_AST_STMT(Kind, ClassName) Kind,
#include "ink/frontend/ast/ast_stmt.def"
#undef INK_AST_STMT
    };

    std::string_view stmtKindName(StmtKind Kind) noexcept;

    class Stmt
    {
        public:
            constexpr StmtKind getKind() const noexcept
            {
                return Kind;
            }

            constexpr core::SourceRange getSourceRange() const noexcept
            {
                return Span;
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr;
            }

        protected:
            constexpr Stmt(StmtKind Kind, core::SourceRange Span) noexcept
                : Kind(Kind),
                  Span(Span)
            {
            }

            ~Stmt() = default;

        private:
            const StmtKind Kind;
            core::SourceRange Span;
    };

#define INK_AST_STMT(Kind, ClassName)                                                     \
    class ClassName;                                                                      \
    template <>                                                                           \
    struct detail::NodeKind<ClassName> : std::integral_constant<StmtKind, StmtKind::Kind> \
    {                                                                                     \
    };
#include "ink/frontend/ast/ast_stmt.def"
#undef INK_AST_STMT

    class DeclStmt final : public detail::TypedNode<Stmt, DeclStmt>
    {
        public:
            constexpr DeclStmt(const Decl* Declaration, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Declaration(Declaration)
            {
            }

            const Decl* Declaration = nullptr;
    };

    class BlockStmt final : public detail::TypedNode<Stmt, BlockStmt>
    {
        public:
            constexpr BlockStmt(std::span<const Stmt* const> Statements, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Statements(Statements)
            {
            }

            std::span<const Stmt* const> Statements;
    };

    class SpliceBlockStmt final : public detail::TypedNode<Stmt, SpliceBlockStmt>
    {
        public:
            constexpr SpliceBlockStmt(std::span<const Stmt* const> Statements, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Statements(Statements)
            {
            }

            std::span<const Stmt* const> Statements;
    };

    class ExprStmt final : public detail::TypedNode<Stmt, ExprStmt>
    {
        public:
            constexpr ExprStmt(const Expr* Expression, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Expression(Expression)
            {
            }

            const Expr* Expression = nullptr;
    };

    class AssignStmt final : public detail::TypedNode<Stmt, AssignStmt>
    {
        public:
            constexpr AssignStmt(const Expr* Target, AssignOpKind Op, core::SourceRange OpSpan, const Expr* Value, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Op(Op),
                  Target(Target),
                  Value(Value),
                  OpSpan(OpSpan)
            {
            }

            AssignOpKind Op = AssignOpKind::Assign;
            const Expr* Target = nullptr;
            const Expr* Value = nullptr;
            core::SourceRange OpSpan;
    };

    struct IfStmtElifBranch
    {
            InitExprHeader Header;
            const BlockStmt* ThenBlock = nullptr;
            core::SourceRange Span;
    };

    class IfStmt final : public detail::TypedNode<Stmt, IfStmt>
    {
        public:
            constexpr IfStmt(InitExprHeader Header, const BlockStmt* ThenBlock, std::span<const IfStmtElifBranch> ElifBranches, const BlockStmt* ElseBlock, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Header(Header),
                  ThenBlock(ThenBlock),
                  ElifBranches(ElifBranches),
                  ElseBlock(ElseBlock)
            {
            }

            InitExprHeader Header;
            const BlockStmt* ThenBlock = nullptr;
            std::span<const IfStmtElifBranch> ElifBranches;
            const BlockStmt* ElseBlock = nullptr;
    };

    struct ComptimeStmtBranch
    {
            std::variant<const BlockStmt*, const SpliceBlockStmt*, const SpliceDecl*> Value;
            core::SourceRange Span;

            constexpr const BlockStmt* block() const noexcept
            {
                auto* const* Ptr = std::get_if<const BlockStmt*>(&Value);
                return Ptr != nullptr ? *Ptr : nullptr;
            }

            constexpr const SpliceBlockStmt* spliceBlock() const noexcept
            {
                auto* const* Ptr = std::get_if<const SpliceBlockStmt*>(&Value);
                return Ptr != nullptr ? *Ptr : nullptr;
            }

            constexpr const SpliceDecl* spliceDecl() const noexcept
            {
                auto* const* Ptr = std::get_if<const SpliceDecl*>(&Value);
                return Ptr != nullptr ? *Ptr : nullptr;
            }
    };

    struct ComptimeStmtElifBranch
    {
            const Expr* Condition = nullptr;
            ComptimeStmtBranch Branch;
            core::SourceRange Span;
    };

    class ComptimeIfStmt final : public detail::TypedNode<Stmt, ComptimeIfStmt>
    {
        public:
            constexpr ComptimeIfStmt(const Expr* Condition, ComptimeStmtBranch ThenBranch, std::span<const ComptimeStmtElifBranch> ElifBranches, std::optional<ComptimeStmtBranch> ElseBranch, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Condition(Condition),
                  ThenBranch(ThenBranch),
                  ElifBranches(ElifBranches),
                  ElseBranch(ElseBranch)
            {
            }

            const Expr* Condition = nullptr;
            ComptimeStmtBranch ThenBranch;
            std::span<const ComptimeStmtElifBranch> ElifBranches;
            std::optional<ComptimeStmtBranch> ElseBranch;
    };

    struct SwitchArm
    {
            bool IsDefault = false;
            std::span<const Expr* const> CaseItems;
            const BlockStmt* Body = nullptr;
            core::SourceRange Span;
    };

    class SwitchStmt final : public detail::TypedNode<Stmt, SwitchStmt>
    {
        public:
            constexpr SwitchStmt(InitExprHeader Header, std::span<const SwitchArm> Arms, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Header(Header),
                  Arms(Arms)
            {
            }

            InitExprHeader Header;
            std::span<const SwitchArm> Arms;
    };

    class WhileStmt final : public detail::TypedNode<Stmt, WhileStmt>
    {
        public:
            constexpr WhileStmt(const Expr* Condition, const BlockStmt* Body, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Condition(Condition),
                  Body(Body)
            {
            }

            const Expr* Condition = nullptr;
            const BlockStmt* Body = nullptr;
    };

    class DoWhileStmt final : public detail::TypedNode<Stmt, DoWhileStmt>
    {
        public:
            constexpr DoWhileStmt(const BlockStmt* Body, const Expr* Condition, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Body(Body),
                  Condition(Condition)
            {
            }

            const BlockStmt* Body = nullptr;
            const Expr* Condition = nullptr;
    };

    class ForStmt final : public detail::TypedNode<Stmt, ForStmt>
    {
        public:
            constexpr ForStmt(std::optional<TokenOrigin> Await, ForHeader Header, const BlockStmt* Body, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Await(Await),
                  Header(Header),
                  Body(Body)
            {
            }

            std::optional<TokenOrigin> Await;
            ForHeader Header;
            const BlockStmt* Body = nullptr;
    };

    class ComptimeForStmt final : public detail::TypedNode<Stmt, ComptimeForStmt>
    {
        public:
            constexpr ComptimeForStmt(ForHeader Header, ComptimeStmtBranch Body, std::uint32_t ForTokenOrdinal, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Header(Header),
                  Body(Body),
                  ForTokenOrdinal(ForTokenOrdinal)
            {
            }

            ForHeader Header;
            ComptimeStmtBranch Body;
            std::uint32_t ForTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
    };

    class LabeledStmt final : public detail::TypedNode<Stmt, LabeledStmt>
    {
        public:
            constexpr LabeledStmt(DeclName Label, const Stmt* Body, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Label(Label),
                  Body(Body)
            {
            }

            DeclName Label;
            const Stmt* Body = nullptr;
    };

    class ComptimeBlockStmt final : public detail::TypedNode<Stmt, ComptimeBlockStmt>
    {
        public:
            constexpr ComptimeBlockStmt(std::span<const Attribute> Attributes, const BlockStmt* Body, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Attributes(Attributes),
                  Body(Body)
            {
            }

            std::span<const Attribute> Attributes;
            const BlockStmt* Body = nullptr;
    };

    class ReturnStmt final : public detail::TypedNode<Stmt, ReturnStmt>
    {
        public:
            constexpr ReturnStmt(const Expr* Value, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Value(Value)
            {
            }

            const Expr* Value = nullptr;
    };

    class BreakStmt final : public detail::TypedNode<Stmt, BreakStmt>
    {
        public:
            constexpr BreakStmt(DeclName Label, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Label(Label)
            {
            }

            DeclName Label;
    };

    class ContinueStmt final : public detail::TypedNode<Stmt, ContinueStmt>
    {
        public:
            constexpr ContinueStmt(DeclName Label, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Label(Label)
            {
            }

            DeclName Label;
    };

    class ComptimeBreakStmt final : public detail::TypedNode<Stmt, ComptimeBreakStmt>
    {
        public:
            constexpr ComptimeBreakStmt(DeclName Label, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Label(Label)
            {
            }

            DeclName Label;
    };

    class ComptimeContinueStmt final : public detail::TypedNode<Stmt, ComptimeContinueStmt>
    {
        public:
            constexpr ComptimeContinueStmt(DeclName Label, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Label(Label)
            {
            }

            DeclName Label;
    };

    class DeferStmt final : public detail::TypedNode<Stmt, DeferStmt>
    {
        public:
            constexpr DeferStmt(const Stmt* Body, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Body(Body)
            {
            }

            const Stmt* Body = nullptr;
    };

    class YieldStmt final : public detail::TypedNode<Stmt, YieldStmt>
    {
        public:
            constexpr YieldStmt(const Expr* Value, TokenOrigin Keyword, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Value(Value),
                  Keyword(Keyword)
            {
            }

            const Expr* Value = nullptr;
            TokenOrigin Keyword;
    };

    class SplicePackStmt final : public detail::TypedNode<Stmt, SplicePackStmt>
    {
        public:
            constexpr SplicePackStmt(const SpliceExpr* Splice, std::uint32_t EllipsisTokenOrdinal, core::SourceRange Span) noexcept
                : TypedNode(Span),
                  Splice(Splice),
                  EllipsisTokenOrdinal(EllipsisTokenOrdinal)
            {
            }

            const SpliceExpr* Splice = nullptr;
            std::uint32_t EllipsisTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
    };

    class ErrorStmt final : public detail::TypedNode<Stmt, ErrorStmt>
    {
        public:
            constexpr explicit ErrorStmt(core::SourceRange Span) noexcept
                : TypedNode(Span)
            {
            }
    };

#define INK_AST_STMT(Kind, ClassName) static_assert(std::is_trivially_destructible_v<ClassName>);
#include "ink/frontend/ast/ast_stmt.def"
#undef INK_AST_STMT
    static_assert(sizeof(void*) != 8U || sizeof(AssignStmt) <= 40U);
} // namespace ink::frontend::ast

#endif
