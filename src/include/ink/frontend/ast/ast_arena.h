#ifndef INK_FRONTEND_AST_AST_ARENA_H
#define INK_FRONTEND_AST_AST_ARENA_H

#include "ink/core/config/config_manager.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <new>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace ink::frontend::ast
{
    // Monotonic bump-pointer allocator for trivially destructible AST nodes and arrays.
    // All allocations remain valid with stable addresses until the arena is destroyed.
    class ASTArena final
    {
        public:
            ASTArena()
                : NextSlabSize(core::ConfigManager::getSize<core::ConfigKind::ASTArenaInitialSlabBytes>()),
                  MaxSlabSize(core::ConfigManager::getSize<core::ConfigKind::ASTArenaMaxSlabBytes>()),
                  SlabGrowthFactor(std::max<std::size_t>(core::ConfigManager::getSize<core::ConfigKind::ASTArenaSlabGrowthFactor>(), 1))
            {
            }

            ASTArena(const ASTArena&) = delete;
            ASTArena& operator=(const ASTArena&) = delete;
            ASTArena(ASTArena&&) noexcept = default;
            ASTArena& operator=(ASTArena&&) noexcept = default;

            // Reject unrepresentable requests before rounding or changing slab state.
            [[nodiscard]] void* allocateRaw(std::size_t Size, std::size_t Alignment)
            {
                constexpr std::size_t MaximumCapacity = std::numeric_limits<std::ptrdiff_t>::max();
                const std::size_t RequestedAlignment = std::max(Alignment, alignof(std::max_align_t));
                if (RequestedAlignment > std::bit_floor(MaximumCapacity))
                {
                    return nullptr;
                }
                const std::size_t EffectiveAlignment = std::bit_ceil(RequestedAlignment);
                const std::size_t EffectiveSize = std::max<std::size_t>(Size, 1);
                const std::size_t MaxPadding = EffectiveAlignment - 1;
                if (EffectiveSize > MaximumCapacity - MaxPadding)
                {
                    return nullptr;
                }
                if (!Slabs.empty())
                {
                    if (void* Memory = Slabs.back().tryAllocate(EffectiveSize, EffectiveAlignment))
                    {
                        return Memory;
                    }
                }
                const std::size_t RequiredCapacity = EffectiveSize + MaxPadding;
                const std::size_t SlabCapacity = NextSlabSize <= MaximumCapacity ? std::max(NextSlabSize, RequiredCapacity) : RequiredCapacity;
                if (NextSlabSize < MaxSlabSize && SlabGrowthFactor > 1)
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
                Slabs.push_back(Slab{std::make_unique<std::byte[]>(SlabCapacity), SlabCapacity});
                return Slabs.back().tryAllocate(EffectiveSize, EffectiveAlignment);
            }

            template <typename NodeType, typename... ArgumentTypes>
            NodeType* allocate(ArgumentTypes&&... Arguments)
            {
                static_assert(std::is_trivially_destructible_v<NodeType>, "ASTArena only owns trivially destructible types");
                void* Memory = allocateStorage(sizeof(NodeType), alignof(NodeType));
                return ::new (Memory) NodeType(std::forward<ArgumentTypes>(Arguments)...);
            }

            template <typename ElementType>
            std::span<ElementType> allocateArray(std::span<const ElementType> Elements)
            {
                static_assert(std::is_trivially_destructible_v<ElementType>, "ASTArena only owns trivially destructible arrays");
                if (Elements.empty())
                {
                    return {};
                }
                if (Elements.size() > std::numeric_limits<std::size_t>::max() / sizeof(ElementType))
                {
                    std::abort();
                }
                void* Memory = allocateStorage(Elements.size_bytes(), alignof(ElementType));
                auto* Target = static_cast<ElementType*>(Memory);
                for (std::size_t Index = 0; Index < Elements.size(); ++Index)
                {
                    ::new (Target + Index) ElementType(Elements[Index]);
                }
                return {Target, Elements.size()};
            }

            std::string_view allocateString(std::string_view Text)
            {
                if (Text.empty())
                {
                    return {};
                }
                void* Memory = allocateStorage(Text.size(), alignof(char));
                std::memcpy(Memory, Text.data(), Text.size());
                return {static_cast<const char*>(Memory), Text.size()};
            }

        private:
            // Typed allocations are infallible under the host allocation policy.
            void* allocateStorage(std::size_t Size, std::size_t Alignment)
            {
                if (void* Memory = allocateRaw(Size, Alignment))
                {
                    return Memory;
                }
                std::abort();
            }

            struct Slab
            {
                    std::unique_ptr<std::byte[]> Data;
                    std::size_t Capacity = 0;
                    std::size_t Used = 0;

                    void* tryAllocate(std::size_t Size, std::size_t Alignment) noexcept
                    {
                        void* Start = Data.get() + Used;
                        std::size_t Remaining = Capacity - Used;
                        if (std::align(Alignment, Size, Start, Remaining) == nullptr)
                        {
                            return nullptr;
                        }
                        Used = Capacity - Remaining + Size;
                        return Start;
                    }
            };

            std::vector<Slab> Slabs;
            std::size_t NextSlabSize = 0;
            std::size_t MaxSlabSize = 0;
            std::size_t SlabGrowthFactor = 1;
    };
} // namespace ink::frontend::ast

#endif
