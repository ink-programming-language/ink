#ifndef INK_CORE_SUPPORT_INDEX_ID_H
#define INK_CORE_SUPPORT_INDEX_ID_H

#include <cstddef>
#include <cstdint>
#include <functional>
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

template <typename Tag>
struct std::hash<ink::core::IndexId<Tag>>
{
        std::size_t operator()(ink::core::IndexId<Tag> Id) const noexcept
        {
            return std::hash<std::uint32_t>{}(Id.Index);
        }
};

#endif
