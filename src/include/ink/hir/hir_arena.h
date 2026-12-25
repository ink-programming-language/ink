#ifndef INK_HIR_HIR_ARENA_H
#define INK_HIR_HIR_ARENA_H

#include "ink/core/support/monotonic_arena.h"

#include <cstddef>
#include <new>
#include <span>
#include <type_traits>
#include <utility>

namespace ink::hir
{
    class HirArena final
    {
        public:
            HirArena() = default;

            HirArena(const HirArena&) = delete;
            HirArena& operator=(const HirArena&) = delete;

            void* allocateBytes(std::size_t Size, std::size_t Align)
            {
                return Storage.allocateStorage(Size, Align);
            }

            template <typename NodeType, typename... ArgTypes>
            NodeType* create(ArgTypes&&... Args)
            {
                static_assert(std::is_trivially_destructible_v<NodeType>);
                void* Memory = allocateBytes(sizeof(NodeType), alignof(NodeType));
                return ::new (Memory) NodeType(std::forward<ArgTypes>(Args)...);
            }

            template <typename ElemType>
            std::span<const ElemType> copySlice(std::span<const ElemType> Elements)
            {
                return Storage.allocateArray(Elements);
            }

        private:
            core::MonotonicByteArena Storage{core::MonotonicByteArenaConfig{.MaxSlabBytes = 1024U * 1024U}};
    };
} // namespace ink::hir

#endif
