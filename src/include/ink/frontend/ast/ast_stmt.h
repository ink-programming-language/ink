#ifndef INK_FRONTEND_AST_AST_STMT_H
#define INK_FRONTEND_AST_AST_STMT_H

#include "ink/frontend/ast/ast_common.h"

#include <cstdint>
#include <span>
#include <string_view>

namespace ink::frontend::ast
{
    class IfStmt;
    class ComptimeIfStmt;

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

        protected:
            constexpr Stmt(StmtKind Kind, core::SourceRange Span) noexcept
                : Kind(Kind),
                  Span(Span)
            {
            }

            ~Stmt() = default;

        private:
            StmtKind Kind;
            core::SourceRange Span;
    };

    class DeclStmt final : public Stmt
    {
        public:
            constexpr DeclStmt(Decl* Declaration, core::SourceRange Span) noexcept
                : Stmt(StmtKind::Decl, Span),
                  Declaration(Declaration)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::Decl;
            }

            Decl* Declaration = nullptr;
    };

    class BlockStmt final : public Stmt
    {
        public:
            constexpr BlockStmt(std::span<Stmt* const> Statements, core::SourceRange Span) noexcept
                : Stmt(StmtKind::Block, Span),
                  Statements(Statements)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::Block;
            }

            std::span<Stmt* const> Statements;
    };

    class SpliceBlockStmt final : public Stmt
    {
        public:
            constexpr SpliceBlockStmt(std::span<Stmt* const> Statements, core::SourceRange Span) noexcept
                : Stmt(StmtKind::SpliceBlock, Span),
                  Statements(Statements)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::SpliceBlock;
            }

            std::span<Stmt* const> Statements;
    };

    class ExprStmt final : public Stmt
    {
        public:
            constexpr ExprStmt(Expr* Expression, core::SourceRange Span) noexcept
                : Stmt(StmtKind::Expr, Span),
                  Expression(Expression)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::Expr;
            }

            Expr* Expression = nullptr;
    };

    class AssignStmt final : public Stmt
    {
        public:
            constexpr AssignStmt(Expr* Target, AssignOpKind Op, core::SourceRange OpSpan, Expr* Value, core::SourceRange Span) noexcept
                : Stmt(StmtKind::Assign, Span),
                  Target(Target),
                  Op(Op),
                  OpSpan(OpSpan),
                  Value(Value)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::Assign;
            }

            Expr* Target = nullptr;
            AssignOpKind Op = AssignOpKind::Assign;
            core::SourceRange OpSpan;
            Expr* Value = nullptr;
    };

    class IfStmt final : public Stmt
    {
        public:
            constexpr IfStmt(Expr* Condition, BlockStmt* ThenBlock, Stmt* ElseBranch, core::SourceRange Span) noexcept
                : Stmt(StmtKind::If, Span),
                  Condition(Condition),
                  ThenBlock(ThenBlock),
                  ElseBranch(ElseBranch)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::If;
            }

            Expr* Condition = nullptr;
            BlockStmt* ThenBlock = nullptr;
            Stmt* ElseBranch = nullptr;
    };

    enum class ComptimeStmtBranchKind : std::uint8_t
    {
        Block,
        SpliceBlock,
        SpliceDecl,
    };

    struct ComptimeStmtBranch
    {
            ComptimeStmtBranchKind Kind = ComptimeStmtBranchKind::Block;
            BlockStmt* Block = nullptr;
            SpliceBlockStmt* SpliceBlock = nullptr;
            SpliceDecl* Splice = nullptr;
            core::SourceRange Span;
    };

    enum class ComptimeStmtElseKind : std::uint8_t
    {
        None,
        ComptimeIf,
        RuntimeIf,
        Branch,
    };

    struct ComptimeStmtElse
    {
            ComptimeStmtElseKind Kind = ComptimeStmtElseKind::None;
            ComptimeIfStmt* ComptimeIf = nullptr;
            IfStmt* RuntimeIf = nullptr;
            ComptimeStmtBranch Branch;
    };

    class ComptimeIfStmt final : public Stmt
    {
        public:
            constexpr ComptimeIfStmt(Expr* Condition, ComptimeStmtBranch ThenBranch, ComptimeStmtElse ElseBranch, core::SourceRange Span) noexcept
                : Stmt(StmtKind::ComptimeIf, Span),
                  Condition(Condition),
                  ThenBranch(ThenBranch),
                  ElseBranch(ElseBranch)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::ComptimeIf;
            }

            Expr* Condition = nullptr;
            ComptimeStmtBranch ThenBranch;
            ComptimeStmtElse ElseBranch;
    };

    class WhileStmt final : public Stmt
    {
        public:
            constexpr WhileStmt(Expr* Condition, BlockStmt* Body, core::SourceRange Span) noexcept
                : Stmt(StmtKind::While, Span),
                  Condition(Condition),
                  Body(Body)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::While;
            }

            Expr* Condition = nullptr;
            BlockStmt* Body = nullptr;
    };

    class DoWhileStmt final : public Stmt
    {
        public:
            constexpr DoWhileStmt(BlockStmt* Body, Expr* Condition, core::SourceRange Span) noexcept
                : Stmt(StmtKind::DoWhile, Span),
                  Body(Body),
                  Condition(Condition)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::DoWhile;
            }

            BlockStmt* Body = nullptr;
            Expr* Condition = nullptr;
    };

    class ForStmt final : public Stmt
    {
        public:
            constexpr ForStmt(ForHeader Header, BlockStmt* Body, core::SourceRange Span) noexcept
                : Stmt(StmtKind::For, Span),
                  Header(Header),
                  Body(Body)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::For;
            }

            ForHeader Header;
            BlockStmt* Body = nullptr;
    };

    class ComptimeForStmt final : public Stmt
    {
        public:
            constexpr ComptimeForStmt(ForHeader Header, ComptimeStmtBranch Body, core::SourceRange Span) noexcept
                : Stmt(StmtKind::ComptimeFor, Span),
                  Header(Header),
                  Body(Body)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::ComptimeFor;
            }

            ForHeader Header;
            ComptimeStmtBranch Body;
    };

    class LabeledLoopStmt final : public Stmt
    {
        public:
            constexpr LabeledLoopStmt(core::Name Label, core::SourceRange LabelSpan, Stmt* Loop, core::SourceRange Span) noexcept
                : Stmt(StmtKind::LabeledLoop, Span),
                  Label(Label),
                  LabelSpan(LabelSpan),
                  Loop(Loop)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::LabeledLoop;
            }

            core::Name Label = core::NAME_None;
            core::SourceRange LabelSpan;
            Stmt* Loop = nullptr;
    };

    class ComptimeBlockStmt final : public Stmt
    {
        public:
            constexpr ComptimeBlockStmt(BlockStmt* Body, core::SourceRange Span) noexcept
                : Stmt(StmtKind::ComptimeBlock, Span),
                  Body(Body)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::ComptimeBlock;
            }

            BlockStmt* Body = nullptr;
    };

    class UnsafeBlockStmt final : public Stmt
    {
        public:
            constexpr UnsafeBlockStmt(BlockStmt* Body, core::SourceRange Span) noexcept
                : Stmt(StmtKind::UnsafeBlock, Span),
                  Body(Body)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::UnsafeBlock;
            }

            BlockStmt* Body = nullptr;
    };

    struct MatchStmtArm
    {
            bool IsSplice = false;
            SpliceDecl* Splice = nullptr;
            Pattern* Pat = nullptr;
            Expr* Guard = nullptr;
            Stmt* Body = nullptr;
            core::SourceRange Span;
    };

    class MatchStmt final : public Stmt
    {
        public:
            constexpr MatchStmt(Expr* Scrutinee, std::span<const MatchStmtArm> Arms, core::SourceRange Span) noexcept
                : Stmt(StmtKind::Match, Span),
                  Scrutinee(Scrutinee),
                  Arms(Arms)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::Match;
            }

            Expr* Scrutinee = nullptr;
            std::span<const MatchStmtArm> Arms;
    };

    enum class ComptimeMatchStmtBodyKind : std::uint8_t
    {
        Stmt,
        SpliceBlock,
        SpliceDecl,
    };

    struct ComptimeMatchStmtArm
    {
            bool IsSplice = false;
            SpliceDecl* Splice = nullptr;
            Pattern* Pat = nullptr;
            Expr* Guard = nullptr;
            ComptimeMatchStmtBodyKind BodyKind = ComptimeMatchStmtBodyKind::Stmt;
            Stmt* Body = nullptr;
            SpliceDecl* BodySplice = nullptr;
            core::SourceRange Span;
    };

    class ComptimeMatchStmt final : public Stmt
    {
        public:
            constexpr ComptimeMatchStmt(Expr* Scrutinee, std::span<const ComptimeMatchStmtArm> Arms, core::SourceRange Span) noexcept
                : Stmt(StmtKind::ComptimeMatch, Span),
                  Scrutinee(Scrutinee),
                  Arms(Arms)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::ComptimeMatch;
            }

            Expr* Scrutinee = nullptr;
            std::span<const ComptimeMatchStmtArm> Arms;
    };

    class ReturnStmt final : public Stmt
    {
        public:
            constexpr ReturnStmt(Expr* Value, core::SourceRange Span) noexcept
                : Stmt(StmtKind::Return, Span),
                  Value(Value)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::Return;
            }

            Expr* Value = nullptr;
    };

    class BreakStmt final : public Stmt
    {
        public:
            constexpr BreakStmt(core::Name Label, core::SourceRange LabelSpan, core::SourceRange Span) noexcept
                : Stmt(StmtKind::Break, Span),
                  Label(Label),
                  LabelSpan(LabelSpan)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::Break;
            }

            core::Name Label = core::NAME_None;
            core::SourceRange LabelSpan;
    };

    class ContinueStmt final : public Stmt
    {
        public:
            constexpr ContinueStmt(core::Name Label, core::SourceRange LabelSpan, core::SourceRange Span) noexcept
                : Stmt(StmtKind::Continue, Span),
                  Label(Label),
                  LabelSpan(LabelSpan)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::Continue;
            }

            core::Name Label = core::NAME_None;
            core::SourceRange LabelSpan;
    };

    class ComptimeBreakStmt final : public Stmt
    {
        public:
            constexpr ComptimeBreakStmt(core::Name Label, core::SourceRange LabelSpan, core::SourceRange Span) noexcept
                : Stmt(StmtKind::ComptimeBreak, Span),
                  Label(Label),
                  LabelSpan(LabelSpan)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::ComptimeBreak;
            }

            core::Name Label = core::NAME_None;
            core::SourceRange LabelSpan;
    };

    class ComptimeContinueStmt final : public Stmt
    {
        public:
            constexpr ComptimeContinueStmt(core::Name Label, core::SourceRange LabelSpan, core::SourceRange Span) noexcept
                : Stmt(StmtKind::ComptimeContinue, Span),
                  Label(Label),
                  LabelSpan(LabelSpan)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::ComptimeContinue;
            }

            core::Name Label = core::NAME_None;
            core::SourceRange LabelSpan;
    };

    class DeferStmt final : public Stmt
    {
        public:
            constexpr DeferStmt(Stmt* Body, core::SourceRange Span) noexcept
                : Stmt(StmtKind::Defer, Span),
                  Body(Body)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::Defer;
            }

            Stmt* Body = nullptr;
    };

    class YieldStmt final : public Stmt
    {
        public:
            constexpr YieldStmt(Expr* Value, core::SourceRange Span) noexcept
                : Stmt(StmtKind::Yield, Span),
                  Value(Value)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::Yield;
            }

            Expr* Value = nullptr;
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
} // namespace ink::frontend::ast

#endif
