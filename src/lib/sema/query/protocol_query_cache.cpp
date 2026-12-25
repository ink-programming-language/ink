#include "ink/core/support/hash.h"
#include "ink/sema/query/protocol_query_cache.h"

namespace ink::sema
{
    std::size_t ProtocolQueryKey::hash() const noexcept
    {
        std::size_t Seed = static_cast<std::size_t>(Op);
        auto Combine = [&Seed](std::size_t Value)
        {
            Seed = core::hashCombine(Seed, Value);
        };
        Combine(CanonicalType.Index);
        Combine(QueryingModule.Index);
        Combine(TemplateDefModule.Index);
        return Seed;
    }

    std::optional<bool> ProtocolQueryCache::find(const ProtocolQueryKey& Key) const noexcept
    {
        const auto Found = Entries.find(Key);
        if (Found == Entries.end())
        {
            return std::nullopt;
        }
        return Found->second;
    }

    void ProtocolQueryCache::store(const ProtocolQueryKey& Key, bool Satisfied)
    {
        Entries[Key] = Satisfied;
    }

    void ProtocolQueryCache::erase(const ProtocolQueryKey& Key) noexcept
    {
        Entries.erase(Key);
    }

    void ProtocolQueryCache::clear() noexcept
    {
        Entries.clear();
    }
} // namespace ink::sema
