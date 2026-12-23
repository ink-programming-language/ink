#ifndef INK_FRONTEND_PARSER_QUOTE_TRAVERSAL_H
#define INK_FRONTEND_PARSER_QUOTE_TRAVERSAL_H

#include "ink/frontend/ast/ast_quote.h"

#include <cstddef>
#include <optional>
#include <span>
#include <vector>

namespace ink::frontend::parser::detail
{
    // Preflight and replay visit the same groups in source order, without
    // consuming the host stack. The outer quote has already been removed.
    class QuoteTraversal final
    {
        public:
            struct Step
            {
                    const ast::QuoteToken& Item;
                    std::size_t Depth;
                    bool Closing;
            };

            explicit QuoteTraversal(std::span<const ast::QuoteToken> Tokens)
                : Remaining(Tokens)
            {
            }

            std::optional<Step> next()
            {
                if (Remaining.empty())
                {
                    if (Parents.empty())
                    {
                        return std::nullopt;
                    }
                    const auto Parent = Parents.back();
                    Parents.pop_back();
                    Remaining = Parent.Siblings;
                    return Step{*Parent.Group, Parents.size(), true};
                }
                const auto& Item = Remaining.front();
                Remaining = Remaining.subspan(1);
                using enum ast::QuoteTokenKind;
                if (Item.Kind == DelimitedGroup || Item.Kind == SpliceBraceGroup || Item.Kind == EscapedSpliceGroup)
                {
                    Parents.push_back({&Item, Remaining});
                    Remaining = Item.Children;
                }
                return Step{Item, Parents.size(), false};
            }

        private:
            struct Frame
            {
                    const ast::QuoteToken* Group;
                    std::span<const ast::QuoteToken> Siblings;
            };

            std::span<const ast::QuoteToken> Remaining;
            std::vector<Frame> Parents;
    };
} // namespace ink::frontend::parser::detail

#endif
