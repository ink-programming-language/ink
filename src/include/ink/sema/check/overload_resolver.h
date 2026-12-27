#ifndef INK_SEMA_CHECK_OVERLOAD_RESOLVER_H
#define INK_SEMA_CHECK_OVERLOAD_RESOLVER_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/frontend/ast/ast_common.h"
#include "ink/hir/hir_builder.h"
#include "ink/hir/hir_expr.h"
#include "ink/hir/types.h"
#include "ink/sema/check/checked_expr.h"
#include "ink/sema/check/conversion_checker.h"
#include "ink/sema/resolve/arg_binder.h"
#include "ink/sema/session/sema_ids.h"

#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <span>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ink::sema
{
    class SemaSession;
    class FfiValidator;
    class TypeResolver;
    class TemplateInstantiator;
    struct SemDeclHeader;
    struct SemFunctionDetail;

    struct ArgumentPlan
    {
            hir::TypeId ParameterType;
            ConversionPlan Conversion;
    };

    struct GenericCallContext
    {
            bool HasExplicitGenericArgs = false;
            std::span<const frontend::ast::GenericArg> ExplicitGenericArgs;
            ScopeId CallScope;
            const hir::MonomorphKey* DefaultHostInstance = nullptr;
            const std::unordered_map<hir::DefId, const hir::MonomorphKey*, hir::DefIdHash>* HostInstances = nullptr;
            std::function<std::optional<CheckedExprResult>(std::size_t, hir::TypeId)> CheckLambda;
    };

    struct DirectCallPlan
    {
            static constexpr std::uint32_t UseDefault = ArgBindResult::Unbound;

            const SemDeclHeader* Header;
            const SemFunctionDetail* Detail;
            const hir::MonomorphKey* InstanceKey = nullptr;
            std::vector<ArgumentPlan> Arguments;
            std::vector<std::uint32_t> ParamToEvalOrderMap;
            std::vector<std::uint32_t> VariadicEvalIndices;
    };

    class OverloadResolver final
    {
        public:
            using ArgumentProbe = std::function<std::optional<ConversionPlan>(std::size_t, hir::TypeId)>;
            OverloadResolver(SemaSession& Session, FfiValidator& Ffi);

            void setInstantiator(TemplateInstantiator* NewInstantiator) noexcept
            {
                Instantiator = NewInstantiator;
            }

            void setTypeResolver(TypeResolver* NewTypes) noexcept
            {
                Types = NewTypes;
            }

            std::optional<DirectCallPlan> resolveDirectCall(std::string_view CalleeName, std::span<const hir::DefId> Candidates, std::span<const frontend::ast::Argument> RawArgs, std::span<const CheckedExprResult> ProbedArgs, bool InComptimeContext, core::SourceId Source, core::SourceRange CallSpan, bool DiagnoseUnavailable = true, const hir::HirExpr* Receiver = nullptr, const ArgumentProbe& Probe = {}, const std::function<void()>& NoViable = {}, const GenericCallContext* GenericCtx = nullptr);
            std::optional<DirectCallPlan> resolveLayeredCall(std::string_view CalleeName, std::span<const std::vector<hir::DefId>> CandidateLayers, std::span<const frontend::ast::Argument> RawArgs, std::span<const CheckedExprResult> ProbedArgs, bool InComptimeContext, core::SourceId Source, core::SourceRange CallSpan, bool DiagnoseUnavailable = true, const hir::HirExpr* Receiver = nullptr, const ArgumentProbe& Probe = {}, const std::function<void()>& NoViable = {}, const GenericCallContext* GenericCtx = nullptr);
            ConversionPlan matchArgument(const CheckedExprResult& Value, hir::TypeId ParameterType, core::SourceId Source, core::SourceRange Span, bool EmitDiag) const;
            std::expected<ConversionPlan, core::Diagnostic> matchVariadicArgument(const CheckedExprResult& Value, hir::AbiKind Abi, core::SourceId Source, core::SourceRange Span) const;
            bool promoteVariadicArg(const CheckedExprResult& Arg, hir::AbiKind Abi, const hir::HirExpr*& OutExpr, hir::HirBuilder& Builder, core::SourceId Source, core::SourceRange Span) const;

        private:
            SemaSession& Session;
            FfiValidator& Ffi;
            TypeResolver* Types = nullptr;
            TemplateInstantiator* Instantiator = nullptr;
    };
} // namespace ink::sema

#endif
