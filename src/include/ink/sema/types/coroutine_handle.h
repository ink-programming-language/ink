#ifndef INK_SEMA_TYPES_COROUTINE_HANDLE_H
#define INK_SEMA_TYPES_COROUTINE_HANDLE_H

#include "ink/hir/types.h"

namespace ink::sema
{
    class SemaSession;

    // Use a validated well-known template identity and a canonical item type.
    hir::TypeId instantiateCoroutineHandle(SemaSession& Session, hir::DefId Template, hir::TypeId Item);
} // namespace ink::sema

#endif
