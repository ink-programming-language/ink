#ifndef INK_CORE_SUPPORT_INDEX_ID_H
#define INK_CORE_SUPPORT_INDEX_ID_H

#include <cstdint>
#include <limits>

namespace ink::core
{
    template <typename Tag>
    struct IndexId
    {
            static constexpr std::uint32_t InvalidIndex = std::numeric_limits<std::uint32_t>::max();
            std::uint32_t Index = InvalidIndex;

            constexpr bool valid() const noexcept
            {
                return Index != InvalidIndex;
            }

            constexpr bool operator==(const IndexId&) const noexcept = default;
    };
} // namespace ink::core

#endif
