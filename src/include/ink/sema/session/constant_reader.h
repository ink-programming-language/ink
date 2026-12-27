#ifndef INK_SEMA_SESSION_CONSTANT_READER_H
#define INK_SEMA_SESSION_CONSTANT_READER_H

#include "ink/hir/types.h"

#include <cstdint>
#include <optional>

namespace ink::sema
{
    class SemaSession;

    // Expose only the scalar facts required by flow. Keep the pool and its
    // recursive value representation inside the session.
    std::optional<std::uint64_t> readConstantIndex(const SemaSession& Session, hir::ConstValId Id) noexcept;
    std::optional<bool> readConstantBool(const SemaSession& Session, hir::ConstValId Id) noexcept;
} // namespace ink::sema

#endif
