#ifndef INK_LIB_SEMA_CHECK_TYPE_CHECKER_DIAGNOSTICS_H
#define INK_LIB_SEMA_CHECK_TYPE_CHECKER_DIAGNOSTICS_H

#include "ink/sema/check/type_checker.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"
#include "ink/sema/session/sema_session.h"

#include <utility>

namespace ink::sema
{
    template <core::DiagnosticKind Kind, typename... ArgumentTypes>
    CheckedExprResult TypeChecker::errorExpr(core::SourceRange Span, ArgumentTypes&&... Args)
    {
        // A suppressed SFINAE diagnostic still leaves the expression ill-typed.
        static_cast<void>(Session.diagEmitter().emitError<Kind>(Active->Source, Span, {}, std::forward<ArgumentTypes>(Args)...));
        return CheckedExprResult::error(Session.typeTable().builtinError());
    }
} // namespace ink::sema

#endif
