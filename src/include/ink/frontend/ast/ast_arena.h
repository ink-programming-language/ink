#ifndef INK_FRONTEND_AST_AST_ARENA_H
#define INK_FRONTEND_AST_AST_ARENA_H

#include "ink/core/support/core_define.h"
#include "ink/core/support/monotonic_arena.h"

#include <cstddef>
#include <span>
#include <string_view>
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
                return Storage.allocate<NodeType>(std::forward<ArgumentTypes>(Arguments)...);
            }

            template <typename ElementType>
            std::span<ElementType> allocateArray(std::span<const ElementType> Elements)
            {
                return Storage.allocateArray(Elements);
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
