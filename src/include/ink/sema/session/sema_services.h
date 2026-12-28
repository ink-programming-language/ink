#ifndef INK_SEMA_SESSION_SEMA_SERVICES_H
#define INK_SEMA_SESSION_SEMA_SERVICES_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name.h"
#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/frontend/ast/ast_common.h"
#include "ink/frontend/ast/ast_decl.h"
#include "ink/frontend/ast/ast_expr.h"
#include "ink/frontend/ast/ast_type.h"
#include "ink/hir/types.h"
#include "ink/sema/session/sema_ids.h"
#include "ink/sema/session/sema_records.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <span>
#include <vector>

namespace ink::sema
{
    struct DeclAttrSummary;
    struct ExpandedContainer;
    struct ValidatedExtend;
    struct SemDeclHeader;

    struct EvalBudgetFrame
    {
            std::uint64_t ExecutedSteps = 0;
            std::size_t CallDepthBase = 0;
    };

    struct EvalBudgetCheckpoint
    {
            std::vector<EvalBudgetFrame> Frames;
            std::uint64_t ExpansionSteps = 0;
            std::size_t ExpansionScopeDepth = 0;
    };

    // Expansion borrows the active evaluator's counters and checkpoints.
    // It must not instantiate an evaluator or maintain a second step counter.
    class ExpansionBudget
    {
        public:
            virtual void beginExpansionBudgetScope(std::uint64_t PreviousSteps = 0) noexcept = 0;
            virtual std::uint64_t endExpansionBudgetScope() noexcept = 0;
            virtual std::optional<core::Diagnostic> consumeExpansionStep(core::SourceId Source, core::SourceRange Span) = 0;
            virtual EvalBudgetCheckpoint saveBudget() const = 0;
            virtual void restoreBudget(const EvalBudgetCheckpoint& Checkpoint) = 0;

        protected:
            ~ExpansionBudget() = default;
    };

    struct FuncTypeAttrSummary
    {
            hir::AbiKind Abi = hir::AbiKind::Ink;
            std::uint64_t AllowMask = 0;
    };

    // Consumers borrow immutable summaries. Only the producer may rebuild a
    // declaration summary after the corresponding query has been invalidated.
    class AttributeSummaryReader
    {
        public:
            virtual const DeclAttrSummary* readDeclarationAttributes(const SemDeclHeader& Header) const = 0;
            virtual std::optional<FuncTypeAttrSummary> readFunctionTypeAttributes(const frontend::ast::FuncType& Node, ScopeId Scope, core::SourceId Source) const = 0;

        protected:
            ~AttributeSummaryReader() = default;
    };

    // The owning driver assembles this view before constructing the resolver.
    // Evaluation is invoked only after all phases have been constructed.
    struct SemaServices
    {
            const AttributeSummaryReader& Attributes;
            std::function<std::optional<hir::ConstValId>(const frontend::ast::Expr*, std::optional<hir::TypeId>, ScopeId, core::SourceId, bool*)> Evaluate;
            std::function<hir::TypeId(hir::DefId, std::span<const frontend::ast::GenericArg>, ScopeId, core::SourceId, core::SourceRange, bool)> InstantiateGenericType;
            std::function<bool(const frontend::ast::Expr*, ScopeId, std::vector<core::Name>&, std::size_t&, core::SourceId, core::SourceRange)> CollectExprPacks;
            std::function<bool(const frontend::ast::TypeNode*, ScopeId, std::vector<core::Name>&, std::size_t&, core::SourceId, core::SourceRange)> CollectTypePacks;
            std::function<bool(const frontend::ast::Param&, ScopeId, std::vector<core::Name>&, std::size_t&, core::SourceId, core::SourceRange)> CollectParamPacks;
            std::function<std::optional<std::size_t>(std::size_t, std::uint64_t, core::SourceId, core::SourceRange)> CheckPackIndex;
            std::function<bool(hir::TypeId, core::SourceId, core::SourceRange)> CheckReadonlySharedTypeAdmissible;
            std::function<std::expected<SplicedCodeSlot, core::Diagnostic>(CodeFragmentId, frontend::ast::CodeSlotKind, HygieneId, ModuleId, std::uint32_t, core::SourceId, core::SourceRange)> SpliceCodeFragment;
            std::function<std::expected<std::vector<SplicedCodeSlot>, core::Diagnostic>(hir::ConstValId, frontend::ast::CodeSlotKind, HygieneId, ModuleId, std::uint32_t, core::SourceId, core::SourceRange)> SpliceCodeSequence;
            std::function<std::expected<ResolvedDynamicIdent, core::Diagnostic>(hir::ConstValId, bool, HygieneId, core::SourceId, core::SourceRange)> ResolveDynamicIdent;

            std::function<bool(const frontend::ast::ForHeader&, ScopeId, HygieneId, core::SourceId, const std::function<bool(ScopeId)>&)> ExpandDeclarationFor;
            std::function<hir::TypeId(const frontend::ast::Expr*, ScopeId, core::SourceId, hir::TypeId)> CheckExpressionType;
            std::function<const ExpandedContainer*(hir::DefId, const ValidatedExtend&, hir::TypeId, ModuleId, core::SourceId, core::SourceRange)> MatchGenericExtend;

            std::optional<hir::ConstValId> evaluateConstant(const frontend::ast::Expr* Expr, hir::TypeId Expected, ScopeId Scope, core::SourceId Source, bool* Overflow = nullptr) const
            {
                return Evaluate(Expr, Expected.valid() ? std::optional(Expected) : std::nullopt, Scope, Source, Overflow);
            }
    };
} // namespace ink::sema

#endif
