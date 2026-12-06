#ifndef INK_FRONTEND_AST_AST_VISITOR_H
#define INK_FRONTEND_AST_AST_VISITOR_H

#include "ink/frontend/ast/ast_decl.h"
#include "ink/frontend/ast/ast_expr.h"
#include "ink/frontend/ast/ast_pattern.h"
#include "ink/frontend/ast/ast_stmt.h"
#include "ink/frontend/ast/ast_type.h"

#include <cassert>
#include <cstdlib>
#include <type_traits>

namespace ink::frontend::ast
{
    template <typename Target, typename Base>
    constexpr bool isa(const Base* Node) noexcept
    {
        return Target::classof(Node);
    }

    template <typename Target, typename Base>
    constexpr auto* dynCast(Base* Node) noexcept
    {
        using ResultType = std::conditional_t<std::is_const_v<Base>, const Target, Target>;
        return isa<Target>(Node) ? static_cast<ResultType*>(Node) : nullptr;
    }

    template <typename Target, typename Base>
    constexpr auto* cast(Base* Node) noexcept
    {
        assert(isa<Target>(Node));
        using ResultType = std::conditional_t<std::is_const_v<Base>, const Target, Target>;
        return static_cast<ResultType*>(Node);
    }

    template <typename Derived, typename Result = void>
    class DeclVisitor
    {
        public:
            Result visit(Decl& Node)
            {
                return visitImpl(Node);
            }

            Result visit(const Decl& Node)
            {
                return visitImpl(Node);
            }

        private:
            template <typename NodeType>
            Result visitImpl(NodeType& Node)
            {
                switch (Node.getKind())
                {
#define INK_AST_DECL(Kind, ClassName) \
    case DeclKind::Kind:              \
        return static_cast<Derived&>(*this).visit##ClassName(static_cast<std::conditional_t<std::is_const_v<NodeType>, const ClassName, ClassName>&>(Node));
#include "ink/frontend/ast/ast_decl.def"
#undef INK_AST_DECL
                }
                std::abort();
            }
    };

    template <typename Derived, typename Result = void>
    class StmtVisitor
    {
        public:
            Result visit(Stmt& Node)
            {
                return visitImpl(Node);
            }

            Result visit(const Stmt& Node)
            {
                return visitImpl(Node);
            }

        private:
            template <typename NodeType>
            Result visitImpl(NodeType& Node)
            {
                switch (Node.getKind())
                {
#define INK_AST_STMT(Kind, ClassName) \
    case StmtKind::Kind:              \
        return static_cast<Derived&>(*this).visit##ClassName(static_cast<std::conditional_t<std::is_const_v<NodeType>, const ClassName, ClassName>&>(Node));
#include "ink/frontend/ast/ast_stmt.def"
#undef INK_AST_STMT
                }
                std::abort();
            }
    };

    template <typename Derived, typename Result = void>
    class ExprVisitor
    {
        public:
            Result visit(Expr& Node)
            {
                return visitImpl(Node);
            }

            Result visit(const Expr& Node)
            {
                return visitImpl(Node);
            }

        private:
            template <typename NodeType>
            Result visitImpl(NodeType& Node)
            {
                switch (Node.getKind())
                {
#define INK_AST_EXPR(Kind, ClassName) \
    case ExprKind::Kind:              \
        return static_cast<Derived&>(*this).visit##ClassName(static_cast<std::conditional_t<std::is_const_v<NodeType>, const ClassName, ClassName>&>(Node));
#include "ink/frontend/ast/ast_expr.def"
#undef INK_AST_EXPR
                }
                std::abort();
            }
    };

    template <typename Derived, typename Result = void>
    class TypeVisitor
    {
        public:
            Result visit(TypeNode& Node)
            {
                return visitImpl(Node);
            }

            Result visit(const TypeNode& Node)
            {
                return visitImpl(Node);
            }

        private:
            template <typename NodeType>
            Result visitImpl(NodeType& Node)
            {
                switch (Node.getKind())
                {
#define INK_AST_TYPE(Kind, ClassName) \
    case TypeKind::Kind:              \
        return static_cast<Derived&>(*this).visit##ClassName(static_cast<std::conditional_t<std::is_const_v<NodeType>, const ClassName, ClassName>&>(Node));
#include "ink/frontend/ast/ast_type.def"
#undef INK_AST_TYPE
                }
                std::abort();
            }
    };

    template <typename Derived, typename Result = void>
    class PatternVisitor
    {
        public:
            Result visit(Pattern& Node)
            {
                return visitImpl(Node);
            }

            Result visit(const Pattern& Node)
            {
                return visitImpl(Node);
            }

        private:
            template <typename NodeType>
            Result visitImpl(NodeType& Node)
            {
                switch (Node.getKind())
                {
#define INK_AST_PATTERN(Kind, ClassName) \
    case PatternKind::Kind:              \
        return static_cast<Derived&>(*this).visit##ClassName(static_cast<std::conditional_t<std::is_const_v<NodeType>, const ClassName, ClassName>&>(Node));
#include "ink/frontend/ast/ast_pattern.def"
#undef INK_AST_PATTERN
                }
                std::abort();
            }
    };
} // namespace ink::frontend::ast

#endif
