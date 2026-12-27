#ifndef INK_SEMA_QUERY_QUALIFICATION_H
#define INK_SEMA_QUERY_QUALIFICATION_H

#include "ink/core/support/core_define.h"

#include <cstddef>
#include <optional>
#include <span>
#include <vector>

namespace ink::sema
{
    // arch-sema-qualification. A node passes iff all its necessary successors pass.
    // Seed failures with their own index. Cycles with no path to a failure survive.
    inline void solveQualification(std::span<const std::vector<std::size_t>> Predecessors, std::span<std::optional<std::size_t>> FailureOrigins)
    {
        INK_CHECK(Predecessors.size() == FailureOrigins.size());
        std::vector<std::size_t> Failed;
        for (std::size_t I = 0U; I < FailureOrigins.size(); ++I)
        {
            if (FailureOrigins[I])
            {
                Failed.push_back(I);
            }
        }
        for (std::size_t I = 0U; I < Failed.size(); ++I)
        {
            const auto Node = Failed[I];
            for (const auto Reader : Predecessors[Node])
            {
                if (!FailureOrigins[Reader])
                {
                    FailureOrigins[Reader] = FailureOrigins[Node];
                    Failed.push_back(Reader);
                }
            }
        }
    }
} // namespace ink::sema

#endif
