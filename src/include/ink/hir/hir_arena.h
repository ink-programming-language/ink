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
                static_assert(std::is_trivially_destructible_v<ElemType>);
                INK_RETURN_IF(Count == 0U, {});
                INK_PANIC_IF(Count > std::numeric_limits<std::size_t>::max() / sizeof(ElemType), "HirArena::allocateArray byte size overflow");
                void* Memory = allocateBytes(Count * sizeof(ElemType), alignof(ElemType));
                auto* Target = static_cast<ElemType*>(Memory);
                for (std::size_t Index = 0; Index < Count; ++Index)
                {
                    ::new (Target + Index) ElemType{};
                }
                return {Target, Count};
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
                const auto Copied = allocateArray<ElemType>(Elements.size());
                for (std::size_t Index = 0; Index < Elements.size(); ++Index)
                {
                    Copied[Index] = Transform(Elements[Index]);
                }
                return Copied;
            }

        private:
            core::MonotonicByteArena Storage{core::MonotonicByteArenaConfig{.MaxSlabBytes = core::MonotonicByteArenaConfig::LargeMaxSlabBytes}};
    };
} // namespace ink::hir

#endif
