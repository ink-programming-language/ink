#ifndef INK_FRONTEND_PARSER_PARSER_H
#define INK_FRONTEND_PARSER_PARSER_H

#include "ink/core/source/source_manager.h"
#include "ink/frontend/ast/ast_context.h"
#include "ink/frontend/ast/ast_decl.h"
#include "ink/frontend/ast/ast_expr.h"
#include "ink/frontend/ast/ast_quote.h"
#include "ink/frontend/ast/ast_stmt.h"
#include "ink/frontend/context.h"
#include "ink/frontend/preprocessor/preprocessor.h"
#include "ink/frontend/tokenizer/tokenizer.h"

#include <memory>
#include <span>

namespace ink::frontend::parser
{
    struct ParsedUnit
    {
            core::SourceId Source;
            std::shared_ptr<const core::SourceBuffer> SourceBuffer;
            ast::ASTContext Context;
            ast::TranslationUnit* Root = nullptr;
            bool Succeeded = false;
    };

    struct ParsedCodeSlot
    {
            ast::CodeSlotKind Kind = ast::CodeSlotKind::Expr;
            bool Succeeded = false;
            ast::Expr* Expression = nullptr;
            std::span<ast::Stmt* const> Statements;
            std::span<ast::Decl* const> Decls;
            std::span<const ast::MatchStmtArm> MatchStmtArms;
            std::span<const ast::ComptimeMatchStmtArm> ComptimeMatchStmtArms;
            std::span<const ast::MatchExprArm> MatchExprArms;
            std::span<const ast::ComptimeDeclMatchArm> ComptimeDeclMatchArms;
    };

    class Parser final
    {
        public:
            explicit Parser(FrontendContext& Context);

            ParsedUnit parse(const preprocessor::PreprocessedBuffer& Input) const;
            ParsedUnit parse(const tokenizer::TokenizedBuffer& Input) const;

            ParsedCodeSlot parseCodeSlot(ast::ASTContext& AstContext, ast::CodeSlotKind Slot, std::span<const ast::QuoteToken> Tokens, core::SourceId Source, core::SourceRange ContainerSpan = {}) const;

        private:
            FrontendContext& Context;
    };

    ParsedUnit parse(FrontendContext& Context, const preprocessor::PreprocessedBuffer& Input);
    ParsedUnit parse(FrontendContext& Context, const tokenizer::TokenizedBuffer& Input);
    ParsedCodeSlot parseCodeSlot(FrontendContext& Context, ast::ASTContext& AstContext, ast::CodeSlotKind Slot, std::span<const ast::QuoteToken> Tokens, core::SourceId Source, core::SourceRange ContainerSpan = {});
} // namespace ink::frontend::parser

#endif
