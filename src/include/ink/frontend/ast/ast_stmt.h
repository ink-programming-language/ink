#ifndef INK_FRONTEND_AST_AST_STMT_H
#define INK_FRONTEND_AST_AST_STMT_H

#include "ink/frontend/ast/ast_common.h"

#include <cstdint>
#include <span>
#include <string_view>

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

    struct IfStmtElifBranch
    {
            InitExprHeader Header;
            BlockStmt* ThenBlock = nullptr;
            core::SourceRange Span;
    };

    class IfStmt final : public Stmt
    {
        public:
            constexpr IfStmt(InitExprHeader Header, BlockStmt* ThenBlock, std::span<const IfStmtElifBranch> ElifBranches, BlockStmt* ElseBlock, core::SourceRange Span) noexcept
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
            BlockStmt* ThenBlock = nullptr;
            std::span<const IfStmtElifBranch> ElifBranches;
            BlockStmt* ElseBlock = nullptr;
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

    struct ComptimeStmtElifBranch
    {
            Expr* Condition = nullptr;
            ComptimeStmtBranch Branch;
            core::SourceRange Span;
    };

    enum class ComptimeStmtElseKind : std::uint8_t
    {
        None,
        Branch,
    };

    struct ComptimeStmtElse
    {
            ComptimeStmtElseKind Kind = ComptimeStmtElseKind::None;
            ComptimeStmtBranch Branch;
    };

    class ComptimeIfStmt final : public Stmt
    {
        public:
            constexpr ComptimeIfStmt(Expr* Condition, ComptimeStmtBranch ThenBranch, std::span<const ComptimeStmtElifBranch> ElifBranches, ComptimeStmtElse ElseBranch, core::SourceRange Span) noexcept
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

            Expr* Condition = nullptr;
            ComptimeStmtBranch ThenBranch;
            std::span<const ComptimeStmtElifBranch> ElifBranches;
            ComptimeStmtElse ElseBranch;
    };

    struct SwitchArm
    {
            bool IsDefault = false;
            std::span<Expr* const> CaseItems;
            BlockStmt* Body = nullptr;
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
            constexpr ForStmt(bool IsAwait, core::SourceRange AwaitSpan, std::uint32_t AwaitTokenOrdinal, ForHeader Header, BlockStmt* Body, core::SourceRange Span) noexcept
                : Stmt(StmtKind::For, Span),
                  IsAwait(IsAwait),
                  AwaitSpan(AwaitSpan),
                  AwaitTokenOrdinal(AwaitTokenOrdinal),
                  Header(Header),
                  Body(Body)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::For;
            }

            bool IsAwait = false;
            core::SourceRange AwaitSpan;
            std::uint32_t AwaitTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
            ForHeader Header;
            BlockStmt* Body = nullptr;
    };

    class ComptimeForStmt final : public Stmt
    {
        public:
            constexpr ComptimeForStmt(ForHeader Header, ComptimeStmtBranch Body, std::uint32_t KeywordTokenOrdinal, core::SourceRange Span) noexcept
                : Stmt(StmtKind::ComptimeFor, Span),
                  Header(Header),
                  Body(Body),
                  KeywordTokenOrdinal(KeywordTokenOrdinal)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::ComptimeFor;
            }

            ForHeader Header;
            ComptimeStmtBranch Body;
            std::uint32_t KeywordTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
    };

    class LabeledStmt final : public Stmt
    {
        public:
            constexpr LabeledStmt(DeclName Label, Stmt* Body, core::SourceRange Span) noexcept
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
            Stmt* Body = nullptr;
    };

    class ComptimeBlockStmt final : public Stmt
    {
        public:
            constexpr ComptimeBlockStmt(std::span<const Attribute> Attributes, BlockStmt* Body, core::SourceRange Span) noexcept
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
            BlockStmt* Body = nullptr;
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
            constexpr YieldStmt(Expr* Value, core::SourceRange KeywordSpan, std::uint32_t KeywordTokenOrdinal, core::SourceRange Span) noexcept
                : Stmt(StmtKind::Yield, Span),
                  Value(Value),
                  KeywordSpan(KeywordSpan),
                  KeywordTokenOrdinal(KeywordTokenOrdinal)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::Yield;
            }

            Expr* Value = nullptr;
            core::SourceRange KeywordSpan;
            std::uint32_t KeywordTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
    };

    class SplicePackStmt final : public Stmt
    {
        public:
            constexpr SplicePackStmt(SpliceExpr* Splice, std::uint32_t KeywordTokenOrdinal, core::SourceRange Span) noexcept
                : Stmt(StmtKind::SplicePack, Span),
                  Splice(Splice),
                  KeywordTokenOrdinal(KeywordTokenOrdinal)
            {
            }

            static constexpr bool classof(const Stmt* Node) noexcept
            {
                return Node != nullptr && Node->getKind() == StmtKind::SplicePack;
            }

            SpliceExpr* Splice = nullptr;
            std::uint32_t KeywordTokenOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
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
