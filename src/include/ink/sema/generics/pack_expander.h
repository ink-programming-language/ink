#ifndef INK_SEMA_GENERICS_PACK_EXPANDER_H
#define INK_SEMA_GENERICS_PACK_EXPANDER_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name.h"
#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/frontend/ast/ast_common.h"
#include "ink/frontend/ast/ast_expr.h"
#include "ink/frontend/ast/ast_type.h"
#include "ink/hir/hir_module.h"
#include "ink/hir/types.h"
#include "ink/sema/session/sema_ids.h"
#include "ink/sema/session/sema_records.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

namespace ink::sema
{
    class SemaSession;

    using PackLengthMap = std::unordered_map<core::Name, std::size_t>;

    class PackExpander final
    {
        public:
            explicit PackExpander(SemaSession& Session);

            bool collectParticipatingPacks(const frontend::ast::Expr* PatternAst, const PackLengthMap& KnownPacks, std::vector<core::Name>& OutPackNames, std::size_t& OutExpandedLen, core::SourceId Source, core::SourceRange Span, bool AllowZeroPacks = false) const;
            bool collectParticipatingPacks(const frontend::ast::TypeNode* PatternAst, const PackLengthMap& KnownPacks, std::vector<core::Name>& OutPackNames, std::size_t& OutExpandedLen, core::SourceId Source, core::SourceRange Span) const;
            bool collectParticipatingPacks(const frontend::ast::WhereItem& PatternAst, const PackLengthMap& KnownPacks, std::vector<core::Name>& OutPackNames, std::size_t& OutExpandedLen, core::SourceId Source, core::SourceRange Span) const;
            bool collectParticipatingPacks(const frontend::ast::CaptureItem& PatternAst, const PackLengthMap& KnownPacks, std::vector<core::Name>& OutPackNames, std::size_t& OutExpandedLen, core::SourceId Source, core::SourceRange Span) const;
            bool collectParticipatingPacks(const frontend::ast::Param& PatternAst, const PackLengthMap& KnownPacks, std::vector<core::Name>& OutPackNames, std::size_t& OutExpandedLen, core::SourceId Source, core::SourceRange Span) const;
            bool collectParticipatingPacks(const frontend::ast::LambdaParam& PatternAst, const PackLengthMap& KnownPacks, std::vector<core::Name>& OutPackNames, std::size_t& OutExpandedLen, core::SourceId Source, core::SourceRange Span) const;

            std::expected<std::size_t, core::Diagnostic> checkPackIndex(std::size_t Length, std::uint64_t Index, core::SourceId Source, core::SourceRange Span) const;
            const ValuePackElement& valuePackElement(const ValuePackBinding& Binding, std::size_t CheckedIndex) const noexcept;
            static PackLengthMap buildPackLengthMap(const SemaSession& Session, ScopeId Scope, const std::unordered_map<core::Name, ValuePackBinding>* ValuePacks = nullptr);
            void scanExprForPacks(const frontend::ast::Expr* Expr, const PackLengthMap& KnownPacks, std::vector<core::Name>& OutNames) const;

        private:
            void scanTypeForPacks(const frontend::ast::TypeNode* Node, const PackLengthMap& KnownPacks, std::vector<core::Name>& OutNames) const;
            bool finalizePackMatch(const PackLengthMap& KnownPacks, const std::vector<core::Name>& Found, std::vector<core::Name>& OutPackNames, std::size_t& OutExpandedLen, core::SourceId Source, core::SourceRange Span, bool AllowZeroPacks) const;

            SemaSession& Session;
    };
} // namespace ink::sema

#endif
