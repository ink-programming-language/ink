#ifndef INK_SEMA_SESSION_TYPE_DISPLAY_H
#define INK_SEMA_SESSION_TYPE_DISPLAY_H

#include "ink/hir/types.h"

#include <string>

namespace ink::sema
{
    class SemaSession;

    std::string formatTypeName(const SemaSession& Session, hir::TypeId Type);
    std::string formatComptimeValue(const SemaSession& Session, hir::ConstValId ConstId);
} // namespace ink::sema

#endif
