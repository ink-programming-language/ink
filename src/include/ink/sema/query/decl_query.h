#ifndef INK_SEMA_QUERY_DECL_QUERY_H
#define INK_SEMA_QUERY_DECL_QUERY_H

#include "ink/core/support/macro_utils.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"

namespace ink::sema
{
    // A completed declaration query needs no result reconstruction. Only the producer
    // installs the declaration's lint snapshot, which stays active through publication.
    template <typename ComputeFn>
    bool runBoolQuery(SemaSession& Session, QueryKind Kind, const SemDeclHeader& Header, ComputeFn&& Compute)
    {
        const auto Key = QueryKey::makeDecl(Kind, Header.Def);
        QueryGuard Guard(Session.queryEngine(), Key, Header.Origin.Source, Header.Origin.Span);
        INK_RETURN_IF(Guard.enterResult() != QueryEnterResult::Entered, Guard.enterResult() == QueryEnterResult::CacheHitCompleted);
        const LintSnapshotGuard LintGuard(Session.lintScopes(), Header.InheritedAllowLintMask);
        const auto Outcome = Compute() ? QueryOutcome::Success : QueryOutcome::Failure;
        return Guard.finish(Outcome) == QueryStatus::Completed;
    }
} // namespace ink::sema

#endif
