#ifndef INK_FRONTEND_AST_AST_VISITOR_H
#define INK_FRONTEND_AST_AST_VISITOR_H

#include "ink/core/support/core_define.h"
#include "ink/frontend/ast/ast_decl.h"
#include "ink/frontend/ast/ast_expr.h"
#include "ink/frontend/ast/ast_stmt.h"
#include "ink/frontend/ast/ast_type.h"

#include <type_traits>

namespace ink::frontend::ast
{
    template <typename Derived, typename Result = void>
    class DeclVisitor
    {
        public:
            Result visit(this auto&& Self, Decl& Node)
            {
                return DeclVisitor::visitImpl(Self, Node);
            }

            Result visit(this auto&& Self, const Decl& Node)
            {
                return DeclVisitor::visitImpl(Self, Node);
            }

            Result visitDecl(this auto&&, Decl&)
            {
                return defaultResult();
            }

            Result visitDecl(this auto&&, const Decl&)
            {
                return defaultResult();
            }

#define INK_AST_DECL(Kind, ClassName)                                \
    Result visit##ClassName(this auto&& Self, ClassName& Node)       \
    {                                                                \
        return Self.visitDecl(Node);                                 \
    }                                                                \
    Result visit##ClassName(this auto&& Self, const ClassName& Node) \
    {                                                                \
        return Self.visitDecl(Node);                                 \
    }
#include "ink/frontend/ast/ast_decl.def"
#undef INK_AST_DECL

        private:
            static constexpr Result defaultResult()
            {
                if constexpr (!std::is_void_v<Result>)
                {
                    return Result{};
                }
            }

            template <typename SelfT, typename NodeType>
            static Result visitImpl(SelfT&& Self, NodeType& Node)
            {
                switch (Node.getKind())
                {
#define INK_AST_DECL(Kind, ClassName) \
    case DeclKind::Kind:              \
        return Self.visit##ClassName(static_cast<std::conditional_t<std::is_const_v<NodeType>, const ClassName, ClassName>&>(Node));
#include "ink/frontend/ast/ast_decl.def"
#undef INK_AST_DECL
                }
                INK_PANIC("unknown AST DeclKind");
            }
    };

    template <typename Derived, typename Result = void>
    class StmtVisitor
    {
        public:
            Result visit(this auto&& Self, Stmt& Node)
            {
                return StmtVisitor::visitImpl(Self, Node);
            }

            Result visit(this auto&& Self, const Stmt& Node)
            {
                return StmtVisitor::visitImpl(Self, Node);
            }

            Result visitStmt(this auto&&, Stmt&)
            {
                return defaultResult();
            }

            Result visitStmt(this auto&&, const Stmt&)
            {
                return defaultResult();
            }

#define INK_AST_STMT(Kind, ClassName)                                \
    Result visit##ClassName(this auto&& Self, ClassName& Node)       \
    {                                                                \
        return Self.visitStmt(Node);                                 \
    }                                                                \
    Result visit##ClassName(this auto&& Self, const ClassName& Node) \
    {                                                                \
        return Self.visitStmt(Node);                                 \
    }
#include "ink/frontend/ast/ast_stmt.def"
#undef INK_AST_STMT

        private:
            static constexpr Result defaultResult()
            {
                if constexpr (!std::is_void_v<Result>)
                {
                    return Result{};
                }
            }

            template <typename SelfT, typename NodeType>
            static Result visitImpl(SelfT&& Self, NodeType& Node)
            {
                switch (Node.getKind())
                {
#define INK_AST_STMT(Kind, ClassName) \
    case StmtKind::Kind:              \
        return Self.visit##ClassName(static_cast<std::conditional_t<std::is_const_v<NodeType>, const ClassName, ClassName>&>(Node));
#include "ink/frontend/ast/ast_stmt.def"
#undef INK_AST_STMT
                }
                INK_PANIC("unknown AST StmtKind");
            }
    };

    template <typename Derived, typename Result = void>
    class ExprVisitor
    {
        public:
            Result visit(this auto&& Self, Expr& Node)
            {
                return ExprVisitor::visitImpl(Self, Node);
            }

            Result visit(this auto&& Self, const Expr& Node)
            {
                return ExprVisitor::visitImpl(Self, Node);
            }

            Result visitExpr(this auto&&, Expr&)
            {
                return defaultResult();
            }

            Result visitExpr(this auto&&, const Expr&)
            {
                return defaultResult();
            }

#define INK_AST_EXPR(Kind, ClassName)                                \
    Result visit##ClassName(this auto&& Self, ClassName& Node)       \
    {                                                                \
        return Self.visitExpr(Node);                                 \
    }                                                                \
    Result visit##ClassName(this auto&& Self, const ClassName& Node) \
    {                                                                \
        return Self.visitExpr(Node);                                 \
    }
#include "ink/frontend/ast/ast_expr.def"
#undef INK_AST_EXPR

        private:
            static constexpr Result defaultResult()
            {
                if constexpr (!std::is_void_v<Result>)
                {
                    return Result{};
                }
            }

            template <typename SelfT, typename NodeType>
            static Result visitImpl(SelfT&& Self, NodeType& Node)
            {
                switch (Node.getKind())
                {
#define INK_AST_EXPR(Kind, ClassName) \
    case ExprKind::Kind:              \
        return Self.visit##ClassName(static_cast<std::conditional_t<std::is_const_v<NodeType>, const ClassName, ClassName>&>(Node));
#include "ink/frontend/ast/ast_expr.def"
#undef INK_AST_EXPR
                }
                INK_PANIC("unknown AST ExprKind");
            }
    };

    template <typename Derived, typename Result = void>
    class TypeVisitor
    {
        public:
            Result visit(this auto&& Self, TypeNode& Node)
            {
                return TypeVisitor::visitImpl(Self, Node);
            }

            Result visit(this auto&& Self, const TypeNode& Node)
            {
                return TypeVisitor::visitImpl(Self, Node);
            }

            Result visitTypeNode(this auto&&, TypeNode&)
            {
                return defaultResult();
            }

            Result visitTypeNode(this auto&&, const TypeNode&)
            {
                return defaultResult();
            }

#define INK_AST_TYPE(Kind, ClassName)                                \
    Result visit##ClassName(this auto&& Self, ClassName& Node)       \
    {                                                                \
        return Self.visitTypeNode(Node);                             \
    }                                                                \
    Result visit##ClassName(this auto&& Self, const ClassName& Node) \
    {                                                                \
        return Self.visitTypeNode(Node);                             \
    }
#include "ink/frontend/ast/ast_type.def"
#undef INK_AST_TYPE

        private:
            static constexpr Result defaultResult()
            {
                if constexpr (!std::is_void_v<Result>)
                {
                    return Result{};
                }
            }

            template <typename SelfT, typename NodeType>
            static Result visitImpl(SelfT&& Self, NodeType& Node)
            {
                switch (Node.getKind())
                {
#define INK_AST_TYPE(Kind, ClassName) \
    case TypeKind::Kind:              \
        return Self.visit##ClassName(static_cast<std::conditional_t<std::is_const_v<NodeType>, const ClassName, ClassName>&>(Node));
#include "ink/frontend/ast/ast_type.def"
#undef INK_AST_TYPE
                }
                INK_PANIC("unknown AST TypeKind");
            }
    };
} // namespace ink::frontend::ast

#endif
