#ifndef INK_LIB_SEMA_CHECK_CANDIDATE_BATCH_H
#define INK_LIB_SEMA_CHECK_CANDIDATE_BATCH_H

#include "ink/sema/query/query_engine.h"

#include <algorithm>
#include <deque>

namespace ink::sema
{
    // The query engine keys tentative reads and writes by diagnostics address.
    struct CandidateBatch
    {
            QueryEngine& Queries;
            std::deque<CandidateDiagnostics> Pending;

            bool needsRetry() const noexcept
            {
                return std::ranges::any_of(Pending, [&](const CandidateDiagnostics& Candidate)
                                           {
                                               return Queries.candidateNeedsRetry(Candidate);
                                           });
            }

            bool finish(CandidateDiagnostics* Winner)
            {
                // A rejected candidate may win after a change. Check the full batch
                // before publishing any winner or forwarding any losing reads.
                const bool Retry = needsRetry();
                bool Finished = !Retry;
                for (auto& Candidate : Pending)
                {
                    if (Retry)
                    {
                        Queries.discardCandidateEffects(Candidate);
                    }
                    else
                    {
                        Finished &= Queries.finishCandidateEffects(Candidate, &Candidate == Winner);
                    }
                }
                Pending.clear();
                return Finished;
            }

            ~CandidateBatch()
            {
                finish(nullptr);
            }
    };
} // namespace ink::sema

#endif
