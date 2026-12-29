#ifndef INK_LIB_SEMA_REFLECT_REFLECT_TYPE_NAME_H
#define INK_LIB_SEMA_REFLECT_REFLECT_TYPE_NAME_H

#include "ink/hir/types.h"

#include <cstdint>
#include <optional>
#include <string>

namespace ink::sema
{
    class SemaSession;

    // Formats a canonical reflection type name under a strict UTF-8 byte budget.
    // Returns std::nullopt if the resulting name would exceed Limit bytes.
    std::optional<std::string> formatReflectTypeNameWithBudget(const SemaSession& Session, hir::TypeId RootType, std::uint64_t Limit, bool OmitOuterModule = false);
} // namespace ink::sema

#endif
