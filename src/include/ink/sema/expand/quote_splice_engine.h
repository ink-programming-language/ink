#ifndef INK_SEMA_EXPAND_QUOTE_SPLICE_ENGINE_H
#define INK_SEMA_EXPAND_QUOTE_SPLICE_ENGINE_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name.h"
#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/frontend/ast/ast_common.h"
#include "ink/frontend/ast/ast_expr.h"
#include "ink/frontend/parser/parser.h"
#include "ink/hir/types.h"
#include "ink/sema/session/sema_ids.h"
#include "ink/sema/session/sema_records.h"

#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <span>
#include <vector>

namespace ink::sema
{
    class SemaSession;
    struct ComptimeValue;

    using QuoteSliceReader = std::function<std::expected<std::vector<ComptimeValue>, core::Diagnostic>(const ComptimeValue&, hir::TypeId, core::SourceId, core::SourceRange)>;

    class QuoteSpliceEngine final
    {
        public:
            using ExplicitKindEvaluator = std::function<std::optional<frontend::ast::CodeSlotKind>(const frontend::ast::Expr*)>;

            explicit QuoteSpliceEngine(SemaSession& Session) noexcept;

            std::vector<CodeSubstitutionSlot> prepareQuoteSlots(std::span<const frontend::ast::QuoteToken> Tokens) const;
            std::vector<CodeSubstitutionSlot> prepareQuoteSlots(std::uint32_t SessionQuoteTemplateId) const;
            ExpansionResult<void> captureQuoteArg(CodeSubstitutionSlot& Slot, const ComptimeValue& Value, const QuoteSliceReader& ReadSlice, core::SourceId Source, core::SourceRange Span) const;
            ExpansionResult<CodeFragmentId> evaluateQuoteTemplate(std::uint32_t SessionQuoteTemplateId, std::span<const CodeSubstitutionSlot> CapturedArgs, core::SourceId EvalSource, core::SourceRange EvalSpan);

            ExpansionResult<CodeFragmentId> evaluateQuoteExpr(const frontend::ast::QuoteExpr& QuoteAst, std::optional<frontend::ast::CodeSlotKind> ExpectedKind, ScopeId ConstructScope, HygieneId ConstructHygiene, const ExplicitKindEvaluator& EvalExplicitKind = {});
            std::expected<SplicedCodeSlot, core::Diagnostic> spliceFragment(CodeFragmentId FragmentId, frontend::ast::CodeSlotKind ExpectedKind, HygieneId CallSiteHygiene, ModuleId SpliceModule, std::uint32_t SpliceTokenOrdinal, core::SourceId SpliceSource, core::SourceRange SpliceSpan);
            std::expected<std::vector<SplicedCodeSlot>, core::Diagnostic> spliceSequence(const ComptimeValue& SequenceVal, frontend::ast::CodeSlotKind ExpectedKind, HygieneId CallSiteHygiene, ModuleId SpliceModule, std::uint32_t SpliceTokenOrdinal, core::SourceId SpliceSource, core::SourceRange SpliceSpan);
            std::optional<core::Diagnostic> validateQuoteSyntax(const CodeFragmentRecord& Fragment);
            const CodeFragmentRecord* getFragment(CodeFragmentId Id) const noexcept;
            const CodeSubstitutionSlot* lookupSubstitution(std::uint32_t SubstitutionOwner, std::uint32_t SubstitutionIndex) const noexcept;

            std::expected<core::Name, core::Diagnostic> validateDynamicIdentString(std::string_view Text, core::SourceId Source, core::SourceRange Span) const;
            std::expected<ResolvedDynamicIdent, core::Diagnostic> resolveDynamicIdentValue(const ComptimeValue& Value, bool AllowReflectionInfo, HygieneId CallSiteHygiene, core::SourceId Source, core::SourceRange Span) const;

        private:
            SemaSession& Session;
    };
} // namespace ink::sema

#endif
