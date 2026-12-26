#ifndef INK_SEMA_CHECK_BINARY_OP_MAP_H
#define INK_SEMA_CHECK_BINARY_OP_MAP_H

#include "ink/core/support/core_define.h"
#include "ink/frontend/ast/ast_common.h"
#include "ink/hir/hir_expr.h"

#include <compare>
#include <cstdint>
#include <iterator>
#include <optional>

namespace ink::sema
{
    enum class BinaryOpDomain : std::uint8_t
    {
        Unsupported,
        Logical,
        Comparison,
        Bitwise,
        Shift,
        Arithmetic,
    };

    namespace detail
    {
        struct BinaryOpDescriptor
        {
                frontend::ast::BinaryOpKind Op;
                BinaryOpDomain Domain;
                std::optional<hir::HirBinaryOpKind> Lowered;
                std::optional<frontend::ast::AssignOpKind> Assignment;
        };

        inline constexpr BinaryOpDescriptor BinaryOpTable[] = {
            {frontend::ast::BinaryOpKind::OrElse, BinaryOpDomain::Unsupported, std::nullopt, std::nullopt},
            {frontend::ast::BinaryOpKind::LogicalOr, BinaryOpDomain::Logical, std::nullopt, std::nullopt},
            {frontend::ast::BinaryOpKind::LogicalAnd, BinaryOpDomain::Logical, std::nullopt, std::nullopt},
            {frontend::ast::BinaryOpKind::Equal, BinaryOpDomain::Comparison, hir::HirBinaryOpKind::Eq, std::nullopt},
            {frontend::ast::BinaryOpKind::NotEqual, BinaryOpDomain::Comparison, hir::HirBinaryOpKind::Ne, std::nullopt},
            {frontend::ast::BinaryOpKind::Less, BinaryOpDomain::Comparison, hir::HirBinaryOpKind::Lt, std::nullopt},
            {frontend::ast::BinaryOpKind::LessEqual, BinaryOpDomain::Comparison, hir::HirBinaryOpKind::Le, std::nullopt},
            {frontend::ast::BinaryOpKind::Greater, BinaryOpDomain::Comparison, hir::HirBinaryOpKind::Gt, std::nullopt},
            {frontend::ast::BinaryOpKind::GreaterEqual, BinaryOpDomain::Comparison, hir::HirBinaryOpKind::Ge, std::nullopt},
            {frontend::ast::BinaryOpKind::In, BinaryOpDomain::Unsupported, std::nullopt, std::nullopt},
            {frontend::ast::BinaryOpKind::NotIn, BinaryOpDomain::Unsupported, std::nullopt, std::nullopt},
            {frontend::ast::BinaryOpKind::BitOr, BinaryOpDomain::Bitwise, hir::HirBinaryOpKind::BitOr, frontend::ast::AssignOpKind::PipeAssign},
            {frontend::ast::BinaryOpKind::BitXor, BinaryOpDomain::Bitwise, hir::HirBinaryOpKind::BitXor, frontend::ast::AssignOpKind::CaretAssign},
            {frontend::ast::BinaryOpKind::BitAnd, BinaryOpDomain::Bitwise, hir::HirBinaryOpKind::BitAnd, frontend::ast::AssignOpKind::AmpAssign},
            {frontend::ast::BinaryOpKind::ShiftLeft, BinaryOpDomain::Shift, hir::HirBinaryOpKind::Shl, frontend::ast::AssignOpKind::ShiftLeftAssign},
            {frontend::ast::BinaryOpKind::ShiftRight, BinaryOpDomain::Shift, hir::HirBinaryOpKind::Shr, frontend::ast::AssignOpKind::ShiftRightAssign},
            {frontend::ast::BinaryOpKind::Add, BinaryOpDomain::Arithmetic, hir::HirBinaryOpKind::Add, frontend::ast::AssignOpKind::PlusAssign},
            {frontend::ast::BinaryOpKind::Sub, BinaryOpDomain::Arithmetic, hir::HirBinaryOpKind::Sub, frontend::ast::AssignOpKind::MinusAssign},
            {frontend::ast::BinaryOpKind::Mul, BinaryOpDomain::Arithmetic, hir::HirBinaryOpKind::Mul, frontend::ast::AssignOpKind::StarAssign},
            {frontend::ast::BinaryOpKind::Div, BinaryOpDomain::Arithmetic, hir::HirBinaryOpKind::Div, frontend::ast::AssignOpKind::SlashAssign},
            {frontend::ast::BinaryOpKind::Mod, BinaryOpDomain::Arithmetic, hir::HirBinaryOpKind::Mod, frontend::ast::AssignOpKind::PercentAssign},
        };

        inline constexpr frontend::ast::BinaryOpKind BinaryOps[] = {
#define INK_AST_BINARY_OP(Name, TokenName, Level) frontend::ast::BinaryOpKind::Name,
#include "ink/frontend/ast/ast_operator.def"
#undef INK_AST_BINARY_OP
        };
        inline constexpr frontend::ast::AssignOpKind AssignOps[] = {
#define INK_AST_ASSIGN_OP(Name) frontend::ast::AssignOpKind::Name,
#include "ink/frontend/ast/ast_operator.def"
#undef INK_AST_ASSIGN_OP
        };

        static_assert(std::size(BinaryOpTable) == std::size(BinaryOps));
        static_assert([]()
                      {
                          for (std::size_t I = 0; I < std::size(BinaryOpTable); ++I)
                          {
                              if (BinaryOpTable[I].Op != BinaryOps[I])
                              {
                                  return false;
                              }
                          }
                          for (const auto Assignment : AssignOps)
                          {
                              unsigned Matches = 0U;
                              for (const auto& Entry : BinaryOpTable)
                              {
                                  if (Entry.Assignment == Assignment)
                                  {
                                      if (!Entry.Lowered)
                                      {
                                          return false;
                                      }
                                      ++Matches;
                                  }
                              }
                              if (Matches != (Assignment == frontend::ast::AssignOpKind::Assign ? 0U : 1U))
                              {
                                  return false;
                              }
                          }
                          return true;
                      }(),
                      "Each compound assignment must select exactly one lowerable binary operator");
    } // namespace detail

    constexpr BinaryOpDomain binaryOpDomain(frontend::ast::BinaryOpKind Op) noexcept
    {
        const auto Index = static_cast<std::size_t>(Op);
        return Index < std::size(detail::BinaryOpTable) ? detail::BinaryOpTable[Index].Domain : BinaryOpDomain::Unsupported;
    }

    constexpr hir::HirBinaryOpKind mapBinaryOp(frontend::ast::BinaryOpKind Op) noexcept
    {
        const auto Index = static_cast<std::size_t>(Op);
        INK_PANIC_IF(Index >= std::size(detail::BinaryOpTable) || !detail::BinaryOpTable[Index].Lowered, "non-arithmetic binary operator lowered as arithmetic");
        return *detail::BinaryOpTable[Index].Lowered;
    }

    constexpr std::optional<frontend::ast::BinaryOpKind> compoundAssignToBinaryOp(frontend::ast::AssignOpKind Op) noexcept
    {
        if (Op == frontend::ast::AssignOpKind::Assign)
        {
            return std::nullopt;
        }
        for (const auto& Entry : detail::BinaryOpTable)
        {
            if (Entry.Assignment == Op)
            {
                return Entry.Op;
            }
        }
        INK_PANIC("unknown compound assignment operator");
    }
    constexpr std::optional<bool> evalOrdering(frontend::ast::BinaryOpKind Op, std::partial_ordering Ord) noexcept
    {
        switch (Op)
        {
        case frontend::ast::BinaryOpKind::Equal:
            return Ord == 0;
        case frontend::ast::BinaryOpKind::NotEqual:
            return Ord != 0;
        case frontend::ast::BinaryOpKind::Less:
            return Ord < 0;
        case frontend::ast::BinaryOpKind::LessEqual:
            return Ord <= 0;
        case frontend::ast::BinaryOpKind::Greater:
            return Ord > 0;
        case frontend::ast::BinaryOpKind::GreaterEqual:
            return Ord >= 0;
        default:
            return std::nullopt;
        }
    }
} // namespace ink::sema

#endif
