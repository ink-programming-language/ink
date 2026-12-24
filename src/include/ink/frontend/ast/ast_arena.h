#ifndef INK_FRONTEND_AST_AST_ARENA_H
#define INK_FRONTEND_AST_AST_ARENA_H

#include "ink/core/support/core_define.h"
#include "ink/core/support/monotonic_arena.h"

#include <cstddef>
#include <cstring>
#include <limits>
#include <new>
#include <span>
#include <string_view>
#include <type_traits>
#include <utility>

namespace ink::frontend::ast
{
    using ASTArenaConfig = core::MonotonicByteArenaConfig;

    // Monotonic bump-pointer allocator for trivially destructible AST nodes and arrays.
    // All allocations remain valid with stable addresses until the arena is destroyed.
    class ASTArena final
    {
        public:
            explicit ASTArena(ASTArenaConfig Config = {}) noexcept
                : Storage(Config)
            {
            }

            ASTArena(const ASTArena&) = delete;
            ASTArena& operator=(const ASTArena&) = delete;
            ASTArena(ASTArena&&) noexcept = default;
            ASTArena& operator=(ASTArena&&) noexcept = default;

            // Reject unrepresentable requests before rounding or changing slab state.
            [[nodiscard]] void* allocateRaw(std::size_t Size, std::size_t Alignment)
            {
                return Storage.allocateRaw(Size, Alignment);
            }

            template <typename NodeType, typename... ArgumentTypes>
            NodeType* allocate(ArgumentTypes&&... Arguments)
            {
                static_assert(std::is_trivially_destructible_v<NodeType>, "ASTArena only owns trivially destructible types");
                void* Memory = Storage.allocateStorage(sizeof(NodeType), alignof(NodeType));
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
                    INK_PANIC("ASTArena::allocateArray byte size overflow");
                }
                void* Memory = Storage.allocateStorage(Elements.size_bytes(), alignof(ElementType));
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

            std::string_view allocateString(std::string_view Text)
            {
                return Storage.copyString(Text);
            }

        private:
            core::MonotonicByteArena Storage;
    };
} // namespace ink::frontend::ast

#endif
