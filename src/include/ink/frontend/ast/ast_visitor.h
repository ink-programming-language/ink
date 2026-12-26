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

    // Keep the mutable and const overloads paired at each step of visitor dispatch.
#define INK_DETAIL_AST_VISITOR_ENTRY(Visitor, Base)                             \
    template <typename... ArgTypes>                                             \
    Result visit(this auto&& Self, Base& Node, ArgTypes&&... Args)              \
    {                                                                           \
        return Visitor::visitImpl(Self, Node, std::forward<ArgTypes>(Args)...); \
    }                                                                           \
    template <typename... ArgTypes>                                             \
    Result visit(this auto&& Self, const Base& Node, ArgTypes&&... Args)        \
    {                                                                           \
        return Visitor::visitImpl(Self, Node, std::forward<ArgTypes>(Args)...); \
    }

#define INK_DETAIL_AST_VISITOR_FALLBACK(Base)                   \
    template <typename... ArgTypes>                             \
    Result visit##Base(this auto&&, Base&, ArgTypes&&...)       \
    {                                                           \
        return detail::defaultVisitorResult<Result>();          \
    }                                                           \
    template <typename... ArgTypes>                             \
    Result visit##Base(this auto&&, const Base&, ArgTypes&&...) \
    {                                                           \
        return detail::defaultVisitorResult<Result>();          \
    }

#define INK_DETAIL_AST_VISITOR_FORWARD(Base, ClassName)                                  \
    template <typename... ArgTypes>                                                      \
    Result visit##ClassName(this auto&& Self, ClassName& Node, ArgTypes&&... Args)       \
    {                                                                                    \
        return Self.visit##Base(Node, std::forward<ArgTypes>(Args)...);                  \
    }                                                                                    \
    template <typename... ArgTypes>                                                      \
    Result visit##ClassName(this auto&& Self, const ClassName& Node, ArgTypes&&... Args) \
    {                                                                                    \
        return Self.visit##Base(Node, std::forward<ArgTypes>(Args)...);                  \
    }

#define INK_DETAIL_AST_VISITOR_CASE(KindType, Kind, ClassName) \
    case KindType::Kind:                                       \
        return Self.visit##ClassName(static_cast<std::conditional_t<std::is_const_v<NodeType>, const ClassName, ClassName>&>(Node), std::forward<ArgTypes>(Args)...);

    template <typename Result = void>
    class DeclVisitor
    {
        public:
            INK_DETAIL_AST_VISITOR_ENTRY(DeclVisitor, Decl)
            INK_DETAIL_AST_VISITOR_FALLBACK(Decl)

#define INK_AST_DECL(Kind, ClassName) INK_DETAIL_AST_VISITOR_FORWARD(Decl, ClassName)
#include "ink/frontend/ast/ast_decl.def"
#undef INK_AST_DECL

        private:
            template <typename SelfT, typename NodeType, typename... ArgTypes>
            static Result visitImpl(SelfT&& Self, NodeType& Node, ArgTypes&&... Args)
            {
                switch (Node.getKind())
                {
#define INK_AST_DECL(Kind, ClassName) INK_DETAIL_AST_VISITOR_CASE(DeclKind, Kind, ClassName)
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
            INK_DETAIL_AST_VISITOR_ENTRY(StmtVisitor, Stmt)
            INK_DETAIL_AST_VISITOR_FALLBACK(Stmt)

#define INK_AST_STMT(Kind, ClassName) INK_DETAIL_AST_VISITOR_FORWARD(Stmt, ClassName)
#include "ink/frontend/ast/ast_stmt.def"
#undef INK_AST_STMT

        private:
            template <typename SelfT, typename NodeType, typename... ArgTypes>
            static Result visitImpl(SelfT&& Self, NodeType& Node, ArgTypes&&... Args)
            {
                switch (Node.getKind())
                {
#define INK_AST_STMT(Kind, ClassName) INK_DETAIL_AST_VISITOR_CASE(StmtKind, Kind, ClassName)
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
            INK_DETAIL_AST_VISITOR_ENTRY(ExprVisitor, Expr)
            INK_DETAIL_AST_VISITOR_FALLBACK(Expr)

#define INK_AST_EXPR(Kind, ClassName) INK_DETAIL_AST_VISITOR_FORWARD(Expr, ClassName)
#include "ink/frontend/ast/ast_expr.def"
#undef INK_AST_EXPR

        private:
            template <typename SelfT, typename NodeType, typename... ArgTypes>
            static Result visitImpl(SelfT&& Self, NodeType& Node, ArgTypes&&... Args)
            {
                switch (Node.getKind())
                {
#define INK_AST_EXPR(Kind, ClassName) INK_DETAIL_AST_VISITOR_CASE(ExprKind, Kind, ClassName)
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
            INK_DETAIL_AST_VISITOR_ENTRY(TypeVisitor, TypeNode)
            INK_DETAIL_AST_VISITOR_FALLBACK(TypeNode)

#define INK_AST_TYPE(Kind, ClassName) INK_DETAIL_AST_VISITOR_FORWARD(TypeNode, ClassName)
#include "ink/frontend/ast/ast_type.def"
#undef INK_AST_TYPE

        private:
            template <typename SelfT, typename NodeType, typename... ArgTypes>
            static Result visitImpl(SelfT&& Self, NodeType& Node, ArgTypes&&... Args)
            {
                switch (Node.getKind())
                {
#define INK_AST_TYPE(Kind, ClassName) INK_DETAIL_AST_VISITOR_CASE(TypeKind, Kind, ClassName)
#include "ink/frontend/ast/ast_type.def"
#undef INK_AST_TYPE
                }
                INK_PANIC("unknown AST TypeKind");
            }
    };

#undef INK_DETAIL_AST_VISITOR_CASE
#undef INK_DETAIL_AST_VISITOR_FORWARD
#undef INK_DETAIL_AST_VISITOR_FALLBACK
#undef INK_DETAIL_AST_VISITOR_ENTRY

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
