#ifndef INK_SEMA_QUERY_PROTOCOL_QUERY_CACHE_H
#define INK_SEMA_QUERY_PROTOCOL_QUERY_CACHE_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/hir/types.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/session/sema_ids.h"
#include "ink/sema/session/sema_records.h"

#include <cstddef>
#include <optional>
#include <unordered_map>
#include <variant>

namespace ink::sema
{
    struct ProtocolQueryKey
    {
            ProtocolOpKind Op = ProtocolOpKind::HasEq;
            hir::TypeId CanonicalType;
            ModuleId QueryingModule;
            ModuleId TemplateDefModule;

            constexpr bool operator==(const ProtocolQueryKey& Other) const noexcept = default;
            std::size_t hash() const noexcept;
    };

    struct ProtocolQueryKeyHash
    {
            std::size_t operator()(const ProtocolQueryKey& Key) const noexcept
            {
                return Key.hash();
            }
    };

    struct UnavailableOperation
    {
            core::Diagnostic Reason;
    };

    struct ReportedOperationError
    {
    };

    template <typename Selection>
    using OperationCheck = std::variant<Selection, UnavailableOperation, PendingExpansionWait, ReportedOperationError>;

    class ProtocolQueryCache final
    {
        public:
            std::optional<bool> find(const ProtocolQueryKey& Key) const noexcept;
            void store(const ProtocolQueryKey& Key, bool Satisfied);
            void erase(const ProtocolQueryKey& Key) noexcept;
            void clear() noexcept;

        private:
            std::unordered_map<ProtocolQueryKey, bool, ProtocolQueryKeyHash> Entries;
    };
} // namespace ink::sema

#endif
