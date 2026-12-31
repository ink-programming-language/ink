#ifndef INK_SEMA_GENERICS_GENERIC_DEDUCER_H
#define INK_SEMA_GENERICS_GENERIC_DEDUCER_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name.h"
#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/frontend/ast/ast_common.h"
#include "ink/frontend/ast/ast_expr.h"
#include "ink/frontend/ast/ast_type.h"
#include "ink/hir/types.h"
#include "ink/sema/generics/pack_expander.h"
#include "ink/sema/session/sema_ids.h"
#include "ink/sema/session/sema_records.h"
#include "ink/sema/session/sema_services.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace ink::sema
{
    class SemaSession;
    class TypeResolver;

    enum class DeductionFailureKind : std::uint8_t
    {
        None,
        SfinaeRejected,
        HardError,
    };

    struct CallArgCandidateView
    {
            std::optional<core::Name> Label;
            hir::TypeId Type;
            hir::PlaceCategory Category = hir::PlaceCategory::Rvalue;
            bool IsUntypedInt = false;
            bool IsUntypedFloat = false;
            bool IsNullPtr = false;
            bool IsDeferredContextualLambda = false;
            std::uint32_t LambdaIndex = 0;
            const frontend::ast::Expr* RawExpr = nullptr;
            core::SourceRange Span;
    };

    struct DeductionArgumentPosition
    {
            std::uint32_t ExpandedArgument = 0;
            std::uint32_t Parameter = 0;
            std::optional<std::uint32_t> LambdaIndex;
            std::optional<hir::TypeId> ExpectedType;
    };

    struct WhereCursor
    {
            std::size_t Segment = 0;
            std::size_t Item = 0;
            std::size_t PackElement = 0;
            std::size_t SpliceElement = 0;
    };

    struct DeductionContinuation
    {
            std::vector<std::optional<hir::GenericArg>> Bindings;
            std::vector<bool> ExplicitBindings;
            bool HasExplicitGenericArgs = false;
            bool PackLengthLocked = false;
            std::vector<DeductionArgumentPosition> Arguments;
            std::vector<std::uint32_t> PendingParameters;
            std::vector<std::optional<std::size_t>> ParamToArg;
            std::vector<std::size_t> PackArgIndices;
            std::vector<CallArgCandidateView> SavedCallArgs;
            std::optional<hir::TypeId> ReturnType;
            WhereCursor NextWhere;
            const hir::MonomorphKey* HostInstance = nullptr;
    };

    struct DeductionResult
    {
            std::optional<PendingExpansionWait> Wait;
            DeductionFailureKind Failure = DeductionFailureKind::None;
            std::vector<hir::GenericArg> CanonicalArgs;
            std::vector<hir::ForwardMode> ForwardModes;
            std::optional<core::Diagnostic> Diagnostic;
            std::unique_ptr<DeductionContinuation> Continuation;

            bool succeeded() const noexcept
            {
                return !Wait.has_value() && Failure == DeductionFailureKind::None;
            }
    };

    class WhereEvaluator final
    {
        public:
            WhereEvaluator(SemaSession& Session, TypeResolver& Types, const SemaServices& Services);

            std::expected<bool, PendingExpansionWait> evaluateWhereClause(const TemplateSkeleton& Skeleton, const hir::MonomorphKey& Subst, ScopeId SubstScope, WhereCursor& NextWhere, bool IsSfinaeContext, bool& OutHardError, core::SourceId UseSource, core::SourceRange UseSpan);

        private:
            SemaSession& Session;
            TypeResolver& Types;
            const SemaServices& Services;
            PackExpander Packs;
    };

    class GenericDeducer final
    {
        public:
            GenericDeducer(SemaSession& Session, TypeResolver& Types, const SemaServices& Services);

            DeductionResult deduceForCall(const TemplateSkeleton& Skeleton, bool HasExplicitGenericArgs, std::span<const frontend::ast::GenericArg> ExplicitArgs, std::span<const CallArgCandidateView> CallArgs, ScopeId CallScope, bool IsSfinaeContext, bool DeferContextualLambdaBody, core::SourceId CallSource, core::SourceRange CallSpan, const hir::MonomorphKey* HostInstance = nullptr, std::size_t FirstExplicit = 0U);
            DeductionResult finishDeductionAfterLambdaBarrier(const TemplateSkeleton& Skeleton, DeductionResult&& PartialResult, std::span<const CallArgCandidateView> CheckedLambdas, ScopeId CallScope, bool IsSfinaeContext, core::SourceId CallSource, core::SourceRange CallSpan);
            DeductionResult deduceForExpectedFuncType(const TemplateSkeleton& Skeleton, bool HasExplicitGenericArgs, std::span<const frontend::ast::GenericArg> ExplicitArgs, const hir::SemFuncSig& ExpectedSig, ScopeId UseScope, bool IsSfinaeContext, core::SourceId UseSource, core::SourceRange UseSpan);
            DeductionResult deduceExplicitOnly(const TemplateSkeleton& Skeleton, std::span<const frontend::ast::GenericArg> ExplicitArgs, ScopeId UseScope, bool IsSfinaeContext, core::SourceId UseSource, core::SourceRange UseSpan);
            DeductionResult deduceOuterTypeArgs(const TemplateSkeleton& OwnerTypeOrAliasSkeleton, core::Name TargetMemberName, bool HasExplicitMethodArgs, std::span<const frontend::ast::GenericArg> ExplicitMethodArgs, std::span<const CallArgCandidateView> CallArgs, ScopeId CallScope, std::optional<hir::TypeId> PlacementPtrType, core::SourceId CallSource, core::SourceRange CallSpan);
            DeductionResult matchTypePattern(const TemplateSkeleton& Skeleton, const frontend::ast::TypeNode* PatternNode, hir::TypeId ConcreteType, ScopeId UseScope, bool IsSfinaeContext, core::SourceId UseSource, core::SourceRange UseSpan);

            WhereEvaluator& whereEvaluator() noexcept
            {
                return Where;
            }

            const PackExpander& packExpander() const noexcept
            {
                return Packs;
            }

        private:
            struct ParamSlot
            {
                    std::optional<hir::GenericArg> Bound;
                    bool Explicit = false;
                    bool HasUntypedInt = false;
                    bool HasUntypedFloat = false;
                    bool Conflict = false;
            };

            bool bindExplicitArgs(const TemplateSkeleton& Skeleton, std::span<const frontend::ast::GenericArg> ExplicitArgs, ScopeId CallScope, std::vector<ParamSlot>& Slots, bool& PackLocked, bool IsSfinaeContext, core::SourceId Source, core::SourceRange Span, DeductionResult& OutFail, std::size_t FirstExplicit = 0U);
            template <typename GetElement>
            bool deduceParameterPack(const TemplateSkeleton& Skeleton, const frontend::ast::TypeNode* Pattern, std::size_t Count, GetElement Get, bool IsCall, std::vector<ParamSlot>& Slots, bool PackLocked, ScopeId Scope, core::SourceId Source);
            bool unifyPatternWithType(const TemplateSkeleton& Skeleton, const frontend::ast::TypeNode* Pattern, hir::TypeId Concrete, bool IsCallArgPosition, bool AllowConstPtrRelax, std::vector<ParamSlot>& Slots, bool PackLocked, ScopeId CallScope, core::SourceId Source, core::SourceRange Span);
            bool fillEmptyPackAndDefaults(const TemplateSkeleton& Skeleton, bool HasExplicitGenericArgs, std::vector<ParamSlot>& Slots, bool IsSfinaeContext, core::SourceId Source, core::SourceRange Span, DeductionResult& OutFail, const hir::MonomorphKey* HostInstance = nullptr);
            ScopeId buildSubstScope(const TemplateSkeleton& Skeleton, std::span<const ParamSlot> Slots, const hir::MonomorphKey* HostInstance = nullptr) const;
            std::optional<hir::GenericArg> evaluateSingleExplicitArg(const TemplateParamDesc& Param, const frontend::ast::Expr* Expr, ScopeId EvalScope, ScopeId ValueTypeResolveScope, core::SourceId Source, core::SourceRange Span, bool IsSfinaeContext, bool& OutHardError);
            bool finalizeAndCheckWhere(const TemplateSkeleton& Skeleton, std::vector<ParamSlot>& Slots, std::vector<hir::ForwardMode> ForwardModes, WhereCursor& Cursor, bool IsSfinaeContext, core::SourceId Source, core::SourceRange Span, DeductionResult& OutResult, const hir::MonomorphKey* HostInstance = nullptr);

            SemaSession& Session;
            TypeResolver& Types;
            const SemaServices& Services;
            PackExpander Packs;
            WhereEvaluator Where;
    };
} // namespace ink::sema

#endif
