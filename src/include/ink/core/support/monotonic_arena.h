#ifndef INK_CORE_SUPPORT_MONOTONIC_ARENA_H
#define INK_CORE_SUPPORT_MONOTONIC_ARENA_H

#include "ink/core/support/core_define.h"
#include "ink/core/support/macro_utils.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <span>
#include <type_traits>
#include <string_view>
#include <utility>
#include <vector>

namespace ink::core
{
    struct MonotonicByteArenaConfig
    {
            static constexpr std::size_t DefaultInitialSlabBytes = 4096U;
            static constexpr std::size_t DefaultMaxSlabBytes = 65536U;
            static constexpr std::size_t LargeMaxSlabBytes = 1024U * 1024U;
            static constexpr std::size_t DefaultSlabGrowthFactor = 2U;

            std::size_t InitialSlabBytes = DefaultInitialSlabBytes;
            std::size_t MaxSlabBytes = DefaultMaxSlabBytes;
            std::size_t SlabGrowthFactor = DefaultSlabGrowthFactor;
    };

    // Monotonic bump-pointer byte allocator with geometric slab growth.
    // All returned pointers and string views remain valid with stable addresses until the arena is destroyed.
    class MonotonicByteArena final
    {
        public:
            static constexpr std::size_t MaximumCapacity = std::numeric_limits<std::ptrdiff_t>::max();

            explicit MonotonicByteArena(MonotonicByteArenaConfig Config = {}) noexcept
                : NextSlabSize(std::clamp<std::size_t>(Config.InitialSlabBytes, 1U, MaximumCapacity)),
                  MaxSlabSize(std::clamp<std::size_t>(Config.MaxSlabBytes, NextSlabSize, MaximumCapacity)),
                  SlabGrowthFactor(std::max<std::size_t>(Config.SlabGrowthFactor, 1U))
            {
            }

            MonotonicByteArena(const MonotonicByteArena&) = delete;
            MonotonicByteArena& operator=(const MonotonicByteArena&) = delete;
            MonotonicByteArena(MonotonicByteArena&&) noexcept = default;
            MonotonicByteArena& operator=(MonotonicByteArena&&) noexcept = default;

            // Reject unrepresentable requests before rounding or changing slab state.
            [[nodiscard]] void* allocateRaw(std::size_t Size, std::size_t Alignment)
            {
                const std::size_t RequestedAlignment = std::max<std::size_t>(Alignment, 1U);
                INK_RETURN_IF(RequestedAlignment > std::bit_floor(MaximumCapacity), nullptr);
                const std::size_t EffectiveAlignment = std::bit_ceil(RequestedAlignment);
                const std::size_t EffectiveSize = std::max<std::size_t>(Size, 1U);
                const std::size_t MaxPadding = EffectiveAlignment - 1U;
                INK_RETURN_IF(EffectiveSize > MaximumCapacity - MaxPadding, nullptr);
                if (!Slabs.empty())
                {
                    if (void* Memory = Slabs.back().tryAllocate(EffectiveSize, EffectiveAlignment))
                    {
                        return Memory;
                    }
                }
                const std::size_t RequiredCapacity = EffectiveSize + MaxPadding;
                const bool IsOversized = !Slabs.empty() && RequiredCapacity > NextSlabSize;
                const std::size_t SlabCapacity = std::max(NextSlabSize, RequiredCapacity);
                if (!IsOversized && NextSlabSize < MaxSlabSize && SlabGrowthFactor > 1U)
                {
                    if (NextSlabSize > MaxSlabSize / SlabGrowthFactor)
                    {
                        NextSlabSize = MaxSlabSize;
                    }
                    else
                    {
                        NextSlabSize *= SlabGrowthFactor;
                    }
                }
                Slab NewSlab{std::make_unique_for_overwrite<std::byte[]>(SlabCapacity), SlabCapacity};
                void* Memory = NewSlab.tryAllocate(EffectiveSize, EffectiveAlignment);
                if (IsOversized)
                {
                    // Keep Slabs.back() as the active bump slab so an oversized allocation does not abandon its remaining free space.
                    Slabs.push_back(std::move(NewSlab));
                    std::swap(Slabs[Slabs.size() - 2U], Slabs.back());
                }
                else
                {
                    Slabs.push_back(std::move(NewSlab));
                }
                return Memory;
            }

            template <typename NodeType, typename... ArgumentTypes>
            NodeType* allocate(ArgumentTypes&&... Arguments)
            {
                static_assert(std::is_trivially_destructible_v<NodeType>, "MonotonicByteArena only owns trivially destructible types");
                void* Memory = allocateStorage(sizeof(NodeType), alignof(NodeType));
                return ::new (Memory) NodeType(std::forward<ArgumentTypes>(Arguments)...);
            }

            template <typename ElementType>
            std::span<ElementType> allocateArray(std::size_t Count)
            {
                static_assert(std::is_trivially_destructible_v<ElementType>, "MonotonicByteArena only owns trivially destructible arrays");
                INK_RETURN_IF(Count == 0U, {});
                INK_PANIC_IF(Count > std::numeric_limits<std::size_t>::max() / sizeof(ElementType), "MonotonicByteArena::allocateArray byte size overflow");
                void* Memory = allocateStorage(Count * sizeof(ElementType), alignof(ElementType));
                auto* Target = static_cast<ElementType*>(Memory);
                for (std::size_t Index = 0U; Index < Count; ++Index)
                {
                    ::new (Target + Index) ElementType{};
                }
                return {Target, Count};
            }

            template <typename ElementType>
            std::span<ElementType> copySlice(std::span<const ElementType> Elements)
            {
                static_assert(std::is_trivially_destructible_v<ElementType>, "MonotonicByteArena only owns trivially destructible arrays");
                INK_RETURN_IF(Elements.empty(), {});
                INK_PANIC_IF(Elements.size() > std::numeric_limits<std::size_t>::max() / sizeof(ElementType), "MonotonicByteArena::copySlice byte size overflow");
                void* Memory = allocateStorage(Elements.size_bytes(), alignof(ElementType));
                if constexpr (std::is_trivially_copyable_v<ElementType>)
                {
                    std::memcpy(Memory, Elements.data(), Elements.size_bytes());
                    return {std::launder(static_cast<ElementType*>(Memory)), Elements.size()};
                }
                else
                {
                    auto* Target = static_cast<ElementType*>(Memory);
                    for (std::size_t Index = 0; Index < Elements.size(); ++Index)
                    {
                        ::new (Target + Index) ElementType(Elements[Index]);
                    }
                    return {Target, Elements.size()};
                }
            }

            template <typename ElementType, typename TransformFn>
            std::span<const ElementType> transformSlice(std::span<const ElementType> Elements, TransformFn&& Transform)
            {
                const auto Copied = allocateArray<ElementType>(Elements.size());
                for (std::size_t Index = 0U; Index < Elements.size(); ++Index)
                {
                    Copied[Index] = Transform(Elements[Index]);
                }
                return Copied;
            }

            // Infallible allocation under the host allocation policy; panics on unrepresentable requests.
            void* allocateStorage(std::size_t Size, std::size_t Alignment)
            {
                if (void* Memory = allocateRaw(Size, Alignment))
                {
                    return Memory;
                }
                INK_PANIC("MonotonicByteArena allocation exceeds representable slab capacity");
            }

            std::string_view copyString(std::string_view Text)
            {
                INK_RETURN_IF(Text.empty(), {});
                void* Memory = allocateStorage(Text.size(), alignof(char));
                std::memcpy(Memory, Text.data(), Text.size());
                return {static_cast<const char*>(Memory), Text.size()};
            }

        private:
            struct Slab
            {
                    std::unique_ptr<std::byte[]> Data;
                    std::size_t Capacity = 0;
                    std::size_t Used = 0;

                    void* tryAllocate(std::size_t Size, std::size_t Alignment) noexcept
                    {
                        void* Start = Data.get() + Used;
                        std::size_t Remaining = Capacity - Used;
                        INK_RETURN_IF(std::align(Alignment, Size, Start, Remaining) == nullptr, nullptr);
                        Used = Capacity - Remaining + Size;
                        return Start;
                    }
            };

            std::vector<Slab> Slabs;
            std::size_t NextSlabSize = 1;
            std::size_t MaxSlabSize = 1;
            std::size_t SlabGrowthFactor = 1;
    };
} // namespace ink::core

#endif
