#ifndef INK_FRONTEND_AST_AST_CONTEXT_H
#define INK_FRONTEND_AST_AST_CONTEXT_H

#include "ink/core/name/name.h"
#include "ink/core/name/name_pool.h"
#include "ink/frontend/ast/ast_arena.h"

#include <cstdint>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

namespace ink::frontend::ast
{
    // Owns the AST arena and provides identifier interning through the process-wide NamePool.
    class ASTContext final
    {
        public:
            ASTContext() = default;
            ASTContext(const ASTContext&) = delete;
            ASTContext& operator=(const ASTContext&) = delete;
            ASTContext(ASTContext&&) noexcept = default;
            ASTContext& operator=(ASTContext&&) noexcept = default;

            auto& arena(this auto&& Self) noexcept
            {
                return std::forward_like<decltype(Self)&>(Self.Arena);
            }

            core::Name internName(std::string_view Spelling) const
            {
                return core::NamePool::instance().intern(Spelling);
            }

            std::string_view nameText(core::Name Value) const noexcept
            {
                return core::NamePool::instance().text(Value);
            }

            template <typename NodeType, typename... ArgumentTypes>
            NodeType* make(ArgumentTypes&&... Arguments)
            {
                return Arena.allocate<NodeType>(std::forward<ArgumentTypes>(Arguments)...);
            }

            template <typename ElementType>
            std::span<const ElementType> copySpan(std::span<const ElementType> Elements)
            {
                return Arena.allocateArray<ElementType>(Elements);
            }

            template <typename ElementType>
            std::span<const ElementType> copySpan(const std::vector<ElementType>& Elements)
            {
                return Arena.allocateArray<ElementType>(std::span<const ElementType>(Elements));
            }

            std::string_view copyString(std::string_view Text)
            {
                return Arena.allocateString(Text);
            }

            std::uint32_t allocateQuoteSubstitutionOwner() noexcept
            {
                const std::uint32_t Owner = NextQuoteSubstitutionOwner++;
                if (NextQuoteSubstitutionOwner == 0U)
                {
                    NextQuoteSubstitutionOwner = 1U;
                }
                return Owner;
            }

        private:
            ASTArena Arena;
            std::uint32_t NextQuoteSubstitutionOwner = 1U;
    };
} // namespace ink::frontend::ast

#endif
