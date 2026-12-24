#ifndef INK_FRONTEND_PARSER_PARSER_H
#define INK_FRONTEND_PARSER_PARSER_H

#include "ink/core/source/source_manager.h"
#include "ink/frontend/ast/ast_context.h"
#include "ink/frontend/ast/ast_decl.h"
#include "ink/frontend/ast/ast_expr.h"
#include "ink/frontend/ast/ast_quote.h"
#include "ink/frontend/ast/ast_stmt.h"
#include "ink/frontend/ast/ast_type.h"
#include "ink/frontend/context.h"
#include "ink/frontend/preprocessor/preprocessor.h"

#include <cstdint>
#include <memory>
#include <span>

namespace ink::frontend::parser
{
    // The unit owns its arena. Published roots and every child edge are read-only.
    struct ParsedUnit
    {
            core::SourceId Source;
            std::shared_ptr<const core::SourceBuffer> SourceBuffer;
            ast::ASTContext Context;
            const ast::TranslationUnit* Root = nullptr;
            bool Succeeded = false;
    };

    // Slot nodes borrow the supplied ASTContext. Substitutions reference
    // original interpolation expressions, so their source arena must also
    // outlive all uses of the result. Replay never mutates the source tree.
    // Reuse the session ASTContext for nested replays so substitution
    // owners remain unique across stages.
    struct ParsedCodeSlot
    {
            ast::CodeSlotKind Kind = ast::CodeSlotKind::Expr;
            bool Succeeded = false;
            std::uint32_t SubstitutionOwner = ast::QuoteSubstitution::InvalidOwner;
            const ast::Expr* Expression = nullptr;
            std::span<const ast::Stmt* const> Statements;
            std::span<const ast::Decl* const> Decls;
            ast::ParamList Params;
            std::span<const ast::TemplateParam> TemplateParams;
            const ast::TypeNode* Type = nullptr;
            std::span<const ast::BaseItem> BaseItems;
    };

    ParsedUnit parse(FrontendContext& Context, const preprocessor::PreprocessedBuffer& Input);
    ParsedCodeSlot parseCodeSlot(FrontendContext& Context, ast::ASTContext& AstContext, ast::CodeSlotKind Slot, std::span<const ast::QuoteToken> Tokens, core::SourceId Source, core::SourceRange ContainerSpan = {});
} // namespace ink::frontend::parser

#endif
