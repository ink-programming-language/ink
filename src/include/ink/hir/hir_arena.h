#ifndef INK_HIR_HIR_ARENA_H
#define INK_HIR_HIR_ARENA_H

#include "ink/core/support/core_define.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/monotonic_arena.h"

#include <cstddef>
#include <limits>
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
            std::span<ElemType> allocateArray(std::size_t Count)
            {
                return Storage.allocateArray<ElemType>(Count);
            }

            template <typename ElemType>
            std::span<const ElemType> copySlice(std::span<const ElemType> Elements)
            {
                return Storage.copySlice(Elements);
            }

            // Let the caller copy any nested slices into this arena as each element is stored.
            template <typename ElemType, typename TransformFn>
            std::span<const ElemType> transformSlice(std::span<const ElemType> Elements, TransformFn&& Transform)
            {
                return Storage.transformSlice(Elements, std::forward<TransformFn>(Transform));
            }

        private:
            core::MonotonicByteArena Storage{core::MonotonicByteArenaConfig{.MaxSlabBytes = core::MonotonicByteArenaConfig::LargeMaxSlabBytes}};
    };
} // namespace ink::hir

#endif
