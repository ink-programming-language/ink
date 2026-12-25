#ifndef INK_HIR_HIR_VISITOR_H
#define INK_HIR_HIR_VISITOR_H

#include "ink/core/support/core_define.h"
#include "ink/hir/hir_expr.h"
#include "ink/hir/hir_stmt.h"

#include <utility>

namespace ink::hir
{
    namespace detail
    {
        template <typename OnExpr, typename OnStmt>
        struct ChildVisitor
        {
                OnExpr& Expr;
                OnStmt& Stmt;

                void visit(const HirExpr* Child) const
                {
                    if (Child)
                    {
                        Expr(*Child);
                    }
                }

                void visit(const HirStmt* Child) const
                {
                    if (Child)
                    {
                        Stmt(*Child);
                    }
                }

                void visit(const HirQuoteArg& Arg) const
                {
                    visit(Arg.Expr);
                }

                void visit(const HirSwitchArm& Arm) const
                {
                    visit(Arm.Body);
                }

                template <typename T>
                void visit(std::span<const T> Children) const
                {
                    for (const auto& Child : Children)
                    {
                        visit(Child);
                    }
                }

                template <typename... Children>
                void operator()(const Children&... Values) const
                {
                    (visit(Values), ...);
                }
        };
    } // namespace detail

    constexpr const char* kindName(HirExprKind Kind) noexcept
    {
        switch (Kind)
        {
#define INK_HIR_EXPR(Name, Type, ...) \
    case HirExprKind::Name:           \
        return #Name;
#include "ink/hir/hir_expr.def"
#undef INK_HIR_EXPR
        }
        INK_PANIC("invalid HIR expr kind");
    }

    template <typename Visitor>
    decltype(auto) visitHir(const HirExpr& Value, Visitor&& Fn)
    {
        switch (Value.kind())
        {
#define INK_HIR_EXPR(Name, Type, ...) \
    case HirExprKind::Name:           \
        return std::forward<Visitor>(Fn)(static_cast<const Type&>(Value));
#include "ink/hir/hir_expr.def"
#undef INK_HIR_EXPR
        }
        INK_PANIC("invalid HIR expr kind");
    }

    // Structural traversal only. Control flow and cleanup edges are analysis-specific.
    template <typename OnExpr, typename OnStmt>
    void forEachChild(const HirExpr& Value, OnExpr&& Expr, OnStmt&& Stmt)
    {
        const detail::ChildVisitor<OnExpr, OnStmt> Visit{Expr, Stmt};
        switch (Value.kind())
        {
#define INK_HIR_EXPR(Name, Type, ...)                                            \
    case HirExprKind::Name:                                                      \
        {                                                                        \
            [[maybe_unused]] const auto& Node = static_cast<const Type&>(Value); \
            Visit(__VA_ARGS__);                                                  \
            return;                                                              \
        }
#include "ink/hir/hir_expr.def"
#undef INK_HIR_EXPR
        }
        INK_PANIC("invalid HIR expr kind");
    }

    constexpr const char* kindName(HirStmtKind Kind) noexcept
    {
        switch (Kind)
        {
#define INK_HIR_STMT(Name, Type, ...) \
    case HirStmtKind::Name:           \
        return #Name;
#include "ink/hir/hir_stmt.def"
#undef INK_HIR_STMT
        }
        INK_PANIC("invalid HIR stmt kind");
    }

    template <typename Visitor>
    decltype(auto) visitHir(const HirStmt& Value, Visitor&& Fn)
    {
        switch (Value.kind())
        {
#define INK_HIR_STMT(Name, Type, ...) \
    case HirStmtKind::Name:           \
        return std::forward<Visitor>(Fn)(static_cast<const Type&>(Value));
#include "ink/hir/hir_stmt.def"
#undef INK_HIR_STMT
        }
        INK_PANIC("invalid HIR stmt kind");
    }

    // Structural traversal only. Control flow and cleanup edges are analysis-specific.
    template <typename OnExpr, typename OnStmt>
    void forEachChild(const HirStmt& Value, OnExpr&& Expr, OnStmt&& Stmt)
    {
        const detail::ChildVisitor<OnExpr, OnStmt> Visit{Expr, Stmt};
        switch (Value.kind())
        {
#define INK_HIR_STMT(Name, Type, ...)                                            \
    case HirStmtKind::Name:                                                      \
        {                                                                        \
            [[maybe_unused]] const auto& Node = static_cast<const Type&>(Value); \
            Visit(__VA_ARGS__);                                                  \
            return;                                                              \
        }
#include "ink/hir/hir_stmt.def"
#undef INK_HIR_STMT
        }
        INK_PANIC("invalid HIR stmt kind");
    }
} // namespace ink::hir

#endif
