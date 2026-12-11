#ifndef INK_FRONTEND_AST_AST_DUMPER_H
#define INK_FRONTEND_AST_AST_DUMPER_H

#include "ink/frontend/ast/ast_decl.h"
#include "ink/frontend/ast/ast_expr.h"
#include "ink/frontend/ast/ast_pattern.h"
#include "ink/frontend/ast/ast_stmt.h"
#include "ink/frontend/ast/ast_type.h"

#include <string>

namespace ink::frontend::ast
{
    std::string dumpAst(const TranslationUnit& Unit);
    std::string dumpDecl(const Decl& Node);
    std::string dumpStmt(const Stmt& Node);
    std::string dumpExpr(const Expr& Node);
    std::string dumpType(const TypeNode& Node);
    std::string dumpPattern(const Pattern& Node);
    std::string dumpParamList(const ParamList& Params);
} // namespace ink::frontend::ast

#endif
