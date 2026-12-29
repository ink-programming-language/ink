#ifndef INK_LIB_SEMA_EXPAND_META_OPTION_UTIL_H
#define INK_LIB_SEMA_EXPAND_META_OPTION_UTIL_H

#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/frontend/ast/ast_common.h"
#include "ink/hir/types.h"
#include "ink/sema/expand/attribute_resolver.h"
#include "ink/sema/session/sema_ids.h"

#include <cstdint>
#include <functional>
#include <string_view>
#include <vector>

namespace ink::sema
{
    class SemaSession;

    using MetaOptionErrorReporter = std::function<void(core::SourceRange, std::string_view)>;

    // Evaluates a single enum value or non-empty array literal of enum values for an attribute/decorator MetaOption.
    // Rejects pack expansions, null elements, empty arrays, and non-unsigned enum values consistently across both.
    bool evalMetaOptionEnumList(SemaSession& Session, const frontend::ast::MetaOption& Opt, hir::TypeId ExpectedEnumTy, ScopeId Scope, core::SourceId Source, const AttributeEvalCallback& Evaluate, const MetaOptionErrorReporter& ReportError, std::vector<std::uint64_t>& OutOrdinals);
} // namespace ink::sema

#endif
