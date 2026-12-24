#ifndef INK_FRONTEND_AST_AST_VISITOR_H
#define INK_FRONTEND_AST_AST_VISITOR_H

#include "ink/core/support/core_define.h"
#include "ink/frontend/ast/ast_decl.h"
#include "ink/frontend/ast/ast_expr.h"
#include "ink/frontend/ast/ast_stmt.h"
#include "ink/frontend/ast/ast_type.h"

#include <type_traits>
#include <utility>

namespace ink::frontend::ast
{
    namespace detail
    {
        template <typename Result>
        constexpr Result defaultVisitorResult()
        {
            if constexpr (!std::is_void_v<Result>)
            {
                return Result{};
            }
        }
    } // namespace detail

    template <typename Result = void>
    class DeclVisitor
    {
        public:
            template <typename... ArgTypes>
            Result visit(this auto&& Self, Decl& Node, ArgTypes&&... Args)
            {
                return DeclVisitor::visitImpl(Self, Node, std::forward<ArgTypes>(Args)...);
            }

            template <typename... ArgTypes>
            Result visit(this auto&& Self, const Decl& Node, ArgTypes&&... Args)
            {
                return DeclVisitor::visitImpl(Self, Node, std::forward<ArgTypes>(Args)...);
            }

            template <typename... ArgTypes>
            Result visitDecl(this auto&&, Decl&, ArgTypes&&...)
            {
                return detail::defaultVisitorResult<Result>();
            }

            template <typename... ArgTypes>
            Result visitDecl(this auto&&, const Decl&, ArgTypes&&...)
            {
                return detail::defaultVisitorResult<Result>();
            }

#define INK_AST_DECL(Kind, ClassName)                                                    \
    template <typename... ArgTypes>                                                      \
    Result visit##ClassName(this auto&& Self, ClassName& Node, ArgTypes&&... Args)       \
    {                                                                                    \
        return Self.visitDecl(Node, std::forward<ArgTypes>(Args)...);                    \
    }                                                                                    \
    template <typename... ArgTypes>                                                      \
    Result visit##ClassName(this auto&& Self, const ClassName& Node, ArgTypes&&... Args) \
    {                                                                                    \
        return Self.visitDecl(Node, std::forward<ArgTypes>(Args)...);                    \
    }
#include "ink/frontend/ast/ast_decl.def"
#undef INK_AST_DECL

        private:
            template <typename SelfT, typename NodeType, typename... ArgTypes>
            static Result visitImpl(SelfT&& Self, NodeType& Node, ArgTypes&&... Args)
            {
                switch (Node.getKind())
                {
#define INK_AST_DECL(Kind, ClassName) \
    case DeclKind::Kind:              \
        return Self.visit##ClassName(static_cast<std::conditional_t<std::is_const_v<NodeType>, const ClassName, ClassName>&>(Node), std::forward<ArgTypes>(Args)...);
#include "ink/frontend/ast/ast_decl.def"
#undef INK_AST_DECL
                }
                INK_PANIC("unknown AST DeclKind");
            }
    };

    template <typename Result = void>
    class StmtVisitor
    {
        public:
            template <typename... ArgTypes>
            Result visit(this auto&& Self, Stmt& Node, ArgTypes&&... Args)
            {
                return StmtVisitor::visitImpl(Self, Node, std::forward<ArgTypes>(Args)...);
            }

            template <typename... ArgTypes>
            Result visit(this auto&& Self, const Stmt& Node, ArgTypes&&... Args)
            {
                return StmtVisitor::visitImpl(Self, Node, std::forward<ArgTypes>(Args)...);
            }

            template <typename... ArgTypes>
            Result visitStmt(this auto&&, Stmt&, ArgTypes&&...)
            {
                return detail::defaultVisitorResult<Result>();
            }

            template <typename... ArgTypes>
            Result visitStmt(this auto&&, const Stmt&, ArgTypes&&...)
            {
                return detail::defaultVisitorResult<Result>();
            }

#define INK_AST_STMT(Kind, ClassName)                                                    \
    template <typename... ArgTypes>                                                      \
    Result visit##ClassName(this auto&& Self, ClassName& Node, ArgTypes&&... Args)       \
    {                                                                                    \
        return Self.visitStmt(Node, std::forward<ArgTypes>(Args)...);                    \
    }                                                                                    \
    template <typename... ArgTypes>                                                      \
    Result visit##ClassName(this auto&& Self, const ClassName& Node, ArgTypes&&... Args) \
    {                                                                                    \
        return Self.visitStmt(Node, std::forward<ArgTypes>(Args)...);                    \
    }
#include "ink/frontend/ast/ast_stmt.def"
#undef INK_AST_STMT

        private:
            template <typename SelfT, typename NodeType, typename... ArgTypes>
            static Result visitImpl(SelfT&& Self, NodeType& Node, ArgTypes&&... Args)
            {
                switch (Node.getKind())
                {
#define INK_AST_STMT(Kind, ClassName) \
    case StmtKind::Kind:              \
        return Self.visit##ClassName(static_cast<std::conditional_t<std::is_const_v<NodeType>, const ClassName, ClassName>&>(Node), std::forward<ArgTypes>(Args)...);
#include "ink/frontend/ast/ast_stmt.def"
#undef INK_AST_STMT
                }
                INK_PANIC("unknown AST StmtKind");
            }
    };

    template <typename Result = void>
    class ExprVisitor
    {
        public:
            template <typename... ArgTypes>
            Result visit(this auto&& Self, Expr& Node, ArgTypes&&... Args)
            {
                return ExprVisitor::visitImpl(Self, Node, std::forward<ArgTypes>(Args)...);
            }

            template <typename... ArgTypes>
            Result visit(this auto&& Self, const Expr& Node, ArgTypes&&... Args)
            {
                return ExprVisitor::visitImpl(Self, Node, std::forward<ArgTypes>(Args)...);
            }

            template <typename... ArgTypes>
            Result visitExpr(this auto&&, Expr&, ArgTypes&&...)
            {
                return detail::defaultVisitorResult<Result>();
            }

            template <typename... ArgTypes>
            Result visitExpr(this auto&&, const Expr&, ArgTypes&&...)
            {
                return detail::defaultVisitorResult<Result>();
            }

#define INK_AST_EXPR(Kind, ClassName)                                                    \
    template <typename... ArgTypes>                                                      \
    Result visit##ClassName(this auto&& Self, ClassName& Node, ArgTypes&&... Args)       \
    {                                                                                    \
        return Self.visitExpr(Node, std::forward<ArgTypes>(Args)...);                    \
    }                                                                                    \
    template <typename... ArgTypes>                                                      \
    Result visit##ClassName(this auto&& Self, const ClassName& Node, ArgTypes&&... Args) \
    {                                                                                    \
        return Self.visitExpr(Node, std::forward<ArgTypes>(Args)...);                    \
    }
#include "ink/frontend/ast/ast_expr.def"
#undef INK_AST_EXPR

        private:
            template <typename SelfT, typename NodeType, typename... ArgTypes>
            static Result visitImpl(SelfT&& Self, NodeType& Node, ArgTypes&&... Args)
            {
                switch (Node.getKind())
                {
#define INK_AST_EXPR(Kind, ClassName) \
    case ExprKind::Kind:              \
        return Self.visit##ClassName(static_cast<std::conditional_t<std::is_const_v<NodeType>, const ClassName, ClassName>&>(Node), std::forward<ArgTypes>(Args)...);
#include "ink/frontend/ast/ast_expr.def"
#undef INK_AST_EXPR
                }
                INK_PANIC("unknown AST ExprKind");
            }
    };

    template <typename Result = void>
    class TypeVisitor
    {
        public:
            template <typename... ArgTypes>
            Result visit(this auto&& Self, TypeNode& Node, ArgTypes&&... Args)
            {
                return TypeVisitor::visitImpl(Self, Node, std::forward<ArgTypes>(Args)...);
            }

            template <typename... ArgTypes>
            Result visit(this auto&& Self, const TypeNode& Node, ArgTypes&&... Args)
            {
                return TypeVisitor::visitImpl(Self, Node, std::forward<ArgTypes>(Args)...);
            }

            template <typename... ArgTypes>
            Result visitTypeNode(this auto&&, TypeNode&, ArgTypes&&...)
            {
                return detail::defaultVisitorResult<Result>();
            }

            template <typename... ArgTypes>
            Result visitTypeNode(this auto&&, const TypeNode&, ArgTypes&&...)
            {
                return detail::defaultVisitorResult<Result>();
            }

#define INK_AST_TYPE(Kind, ClassName)                                                    \
    template <typename... ArgTypes>                                                      \
    Result visit##ClassName(this auto&& Self, ClassName& Node, ArgTypes&&... Args)       \
    {                                                                                    \
        return Self.visitTypeNode(Node, std::forward<ArgTypes>(Args)...);                \
    }                                                                                    \
    template <typename... ArgTypes>                                                      \
    Result visit##ClassName(this auto&& Self, const ClassName& Node, ArgTypes&&... Args) \
    {                                                                                    \
        return Self.visitTypeNode(Node, std::forward<ArgTypes>(Args)...);                \
    }
#include "ink/frontend/ast/ast_type.def"
#undef INK_AST_TYPE

        private:
            template <typename SelfT, typename NodeType, typename... ArgTypes>
            static Result visitImpl(SelfT&& Self, NodeType& Node, ArgTypes&&... Args)
            {
                switch (Node.getKind())
                {
#define INK_AST_TYPE(Kind, ClassName) \
    case TypeKind::Kind:              \
        return Self.visit##ClassName(static_cast<std::conditional_t<std::is_const_v<NodeType>, const ClassName, ClassName>&>(Node), std::forward<ArgTypes>(Args)...);
#include "ink/frontend/ast/ast_type.def"
#undef INK_AST_TYPE
                }
                INK_PANIC("unknown AST TypeKind");
            }
    };

    template <typename Result = void>
    class ASTVisitor : public DeclVisitor<Result>, public StmtVisitor<Result>, public ExprVisitor<Result>, public TypeVisitor<Result>
    {
        public:
            using DeclVisitor<Result>::visit;
            using StmtVisitor<Result>::visit;
            using ExprVisitor<Result>::visit;
            using TypeVisitor<Result>::visit;
    };
} // namespace ink::frontend::ast

#endif
