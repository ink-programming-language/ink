#ifndef INK_SEMA_RESOLVE_QUALIFIED_PATH_UTIL_H
#define INK_SEMA_RESOLVE_QUALIFIED_PATH_UTIL_H

#include "ink/core/name/name.h"
#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/frontend/ast/ast_expr.h"
#include "ink/sema/resolve/name_resolver.h"

#include <optional>
#include <span>
#include <unordered_set>
#include <vector>

namespace ink::sema
{
    class SemaSession;

    // Shared dependency walk over names used by type and expression paths.
    void collectUnboundReferences(const frontend::ast::Expr* Expr, std::vector<core::Name>& References);
    bool exprMentionsAnyName(const frontend::ast::Expr* Expr, const std::unordered_set<core::Name>& Names);
    bool typeMentionsAnyName(const frontend::ast::TypeNode* Node, const std::unordered_set<core::Name>& Names);
    std::vector<core::Name> typeParameterReferences(const SemaSession& Session, const frontend::ast::TypeNode* Node, ScopeId Scope);
    bool referencesTemplateParameter(const SemaSession& Session, const frontend::ast::Expr* Expr, ScopeId Scope);

    // Flatten a dot-delimited MemberAccess chain ending at an Identifier into ordered segments (size >= 2).
    std::optional<std::vector<core::Name>> flattenQualifiedExprPath(const frontend::ast::Expr* Expr);

    // Emit specific lookup diagnostics (private access, forbidden #[init] reference, module/symbol ambiguity).
    // Returns true if a specific diagnostic was emitted.
    bool diagnoseQualifiedLookupFailure(SemaSession& Session, const QualifiedPathResult& Qual, std::span<const core::Name> Segments, core::SourceId Source, core::SourceRange FallbackSpan, std::span<const core::SourceRange> SegmentSpans = {});
} // namespace ink::sema

#endif
