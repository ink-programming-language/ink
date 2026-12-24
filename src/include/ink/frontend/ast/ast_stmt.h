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

    class DeclStmt final : public Stmt
    {
        public:
            constexpr DeclStmt(const Decl* Declaration, core::SourceRange Span) noexcept
                : Stmt(StmtKind::Decl, Span),
                  Declaration(Declaration)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::Decl;
            }

            const Decl* Declaration = nullptr;
    };

    class BlockStmt final : public Stmt
    {
        public:
            constexpr BlockStmt(std::span<const Stmt* const> Statements, core::SourceRange Span) noexcept
                : Stmt(StmtKind::Block, Span),
                  Statements(Statements)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::Block;
            }

            std::span<const Stmt* const> Statements;
    };

    class SpliceBlockStmt final : public Stmt
    {
        public:
            constexpr SpliceBlockStmt(std::span<const Stmt* const> Statements, core::SourceRange Span) noexcept
                : Stmt(StmtKind::SpliceBlock, Span),
                  Statements(Statements)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::SpliceBlock;
            }

            std::span<const Stmt* const> Statements;
    };

    class ExprStmt final : public Stmt
    {
        public:
            constexpr ExprStmt(const Expr* Expression, core::SourceRange Span) noexcept
                : Stmt(StmtKind::Expr, Span),
                  Expression(Expression)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::Expr;
            }

            const Expr* Expression = nullptr;
    };

    class AssignStmt final : public Stmt
    {
        public:
            constexpr AssignStmt(const Expr* Target, AssignOpKind Op, core::SourceRange OpSpan, const Expr* Value, core::SourceRange Span) noexcept
                : Stmt(StmtKind::Assign, Span),
                  Op(Op),
                  Target(Target),
                  Value(Value),
                  OpSpan(OpSpan)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::Assign;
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

    class IfStmt final : public Stmt
    {
        public:
            constexpr IfStmt(InitExprHeader Header, const BlockStmt* ThenBlock, std::span<const IfStmtElifBranch> ElifBranches, const BlockStmt* ElseBlock, core::SourceRange Span) noexcept
                : Stmt(StmtKind::If, Span),
                  Header(Header),
                  ThenBlock(ThenBlock),
                  ElifBranches(ElifBranches),
                  ElseBlock(ElseBlock)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::If;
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

    class ComptimeIfStmt final : public Stmt
    {
        public:
            constexpr ComptimeIfStmt(const Expr* Condition, ComptimeStmtBranch ThenBranch, std::span<const ComptimeStmtElifBranch> ElifBranches, std::optional<ComptimeStmtBranch> ElseBranch, core::SourceRange Span) noexcept
                : Stmt(StmtKind::ComptimeIf, Span),
                  Condition(Condition),
                  ThenBranch(ThenBranch),
                  ElifBranches(ElifBranches),
                  ElseBranch(ElseBranch)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::ComptimeIf;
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

    class SwitchStmt final : public Stmt
    {
        public:
            constexpr SwitchStmt(InitExprHeader Header, std::span<const SwitchArm> Arms, core::SourceRange Span) noexcept
                : Stmt(StmtKind::Switch, Span),
                  Header(Header),
                  Arms(Arms)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::Switch;
            }

            InitExprHeader Header;
            std::span<const SwitchArm> Arms;
    };

    class WhileStmt final : public Stmt
    {
        public:
            constexpr WhileStmt(const Expr* Condition, const BlockStmt* Body, core::SourceRange Span) noexcept
                : Stmt(StmtKind::While, Span),
                  Condition(Condition),
                  Body(Body)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::While;
            }

            const Expr* Condition = nullptr;
            const BlockStmt* Body = nullptr;
    };

    class DoWhileStmt final : public Stmt
    {
        public:
            constexpr DoWhileStmt(const BlockStmt* Body, const Expr* Condition, core::SourceRange Span) noexcept
                : Stmt(StmtKind::DoWhile, Span),
                  Body(Body),
                  Condition(Condition)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::DoWhile;
            }

            const BlockStmt* Body = nullptr;
            const Expr* Condition = nullptr;
    };

    class ForStmt final : public Stmt
    {
        public:
            constexpr ForStmt(std::optional<TokenOrigin> Await, ForHeader Header, const BlockStmt* Body, core::SourceRange Span) noexcept
                : Stmt(StmtKind::For, Span),
                  Await(Await),
                  Header(Header),
                  Body(Body)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::For;
            }

            std::optional<TokenOrigin> Await;
            ForHeader Header;
            const BlockStmt* Body = nullptr;
    };

    class ComptimeForStmt final : public Stmt
    {
        public:
            constexpr ComptimeForStmt(ForHeader Header, ComptimeStmtBranch Body, std::uint32_t ForTokenOrdinal, core::SourceRange Span) noexcept
                : Stmt(StmtKind::ComptimeFor, Span),
                  Header(Header),
                  Body(Body),
                  ForTokenOrdinal(ForTokenOrdinal)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::ComptimeFor;
            }

            ForHeader Header;
            ComptimeStmtBranch Body;
            std::uint32_t ForTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
    };

    class LabeledStmt final : public Stmt
    {
        public:
            constexpr LabeledStmt(DeclName Label, const Stmt* Body, core::SourceRange Span) noexcept
                : Stmt(StmtKind::Labeled, Span),
                  Label(Label),
                  Body(Body)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::Labeled;
            }

            DeclName Label;
            const Stmt* Body = nullptr;
    };

    class ComptimeBlockStmt final : public Stmt
    {
        public:
            constexpr ComptimeBlockStmt(std::span<const Attribute> Attributes, const BlockStmt* Body, core::SourceRange Span) noexcept
                : Stmt(StmtKind::ComptimeBlock, Span),
                  Attributes(Attributes),
                  Body(Body)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::ComptimeBlock;
            }

            std::span<const Attribute> Attributes;
            const BlockStmt* Body = nullptr;
    };

    class ReturnStmt final : public Stmt
    {
        public:
            constexpr ReturnStmt(const Expr* Value, core::SourceRange Span) noexcept
                : Stmt(StmtKind::Return, Span),
                  Value(Value)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::Return;
            }

            const Expr* Value = nullptr;
    };

    class BreakStmt final : public Stmt
    {
        public:
            constexpr BreakStmt(DeclName Label, core::SourceRange Span) noexcept
                : Stmt(StmtKind::Break, Span),
                  Label(Label)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::Break;
            }

            DeclName Label;
    };

    class ContinueStmt final : public Stmt
    {
        public:
            constexpr ContinueStmt(DeclName Label, core::SourceRange Span) noexcept
                : Stmt(StmtKind::Continue, Span),
                  Label(Label)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::Continue;
            }

            DeclName Label;
    };

    class ComptimeBreakStmt final : public Stmt
    {
        public:
            constexpr ComptimeBreakStmt(DeclName Label, core::SourceRange Span) noexcept
                : Stmt(StmtKind::ComptimeBreak, Span),
                  Label(Label)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::ComptimeBreak;
            }

            DeclName Label;
    };

    class ComptimeContinueStmt final : public Stmt
    {
        public:
            constexpr ComptimeContinueStmt(DeclName Label, core::SourceRange Span) noexcept
                : Stmt(StmtKind::ComptimeContinue, Span),
                  Label(Label)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::ComptimeContinue;
            }

            DeclName Label;
    };

    class DeferStmt final : public Stmt
    {
        public:
            constexpr DeferStmt(const Stmt* Body, core::SourceRange Span) noexcept
                : Stmt(StmtKind::Defer, Span),
                  Body(Body)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::Defer;
            }

            const Stmt* Body = nullptr;
    };

    class YieldStmt final : public Stmt
    {
        public:
            constexpr YieldStmt(const Expr* Value, TokenOrigin Keyword, core::SourceRange Span) noexcept
                : Stmt(StmtKind::Yield, Span),
                  Value(Value),
                  Keyword(Keyword)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::Yield;
            }

            const Expr* Value = nullptr;
            TokenOrigin Keyword;
    };

    class SplicePackStmt final : public Stmt
    {
        public:
            constexpr SplicePackStmt(const SpliceExpr* Splice, std::uint32_t EllipsisTokenOrdinal, core::SourceRange Span) noexcept
                : Stmt(StmtKind::SplicePack, Span),
                  Splice(Splice),
                  EllipsisTokenOrdinal(EllipsisTokenOrdinal)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::SplicePack;
            }

            const SpliceExpr* Splice = nullptr;
            std::uint32_t EllipsisTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
    };

    class ErrorStmt final : public Stmt
    {
        public:
            constexpr explicit ErrorStmt(core::SourceRange Span) noexcept
                : Stmt(StmtKind::Error, Span)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::Error;
            }
    };

#define INK_AST_STMT(Kind, ClassName) static_assert(std::is_trivially_destructible_v<ClassName>);
#include "ink/frontend/ast/ast_stmt.def"
#undef INK_AST_STMT
    static_assert(sizeof(void*) != 8U || sizeof(AssignStmt) <= 40U);
} // namespace ink::frontend::ast

#endif
