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

namespace ink::frontend::ast
{
    class MemberAccessExpr;
} // namespace ink::frontend::ast

namespace ink::sema
{
    class SemaSession;
    class FfiValidator;
    class TypeResolver;
    class TemplateInstantiator;
    struct SemDeclHeader;
    struct SemFunctionDetail;
    struct SemSignatureDetail;

    struct CallArgumentBinding
    {
            std::uint32_t SourceArgument = 0;
            std::uint32_t Parameter = 0;

            bool operator==(const CallArgumentBinding&) const noexcept = default;
    };

    class CallBindingObserver
    {
        public:
            virtual ~CallBindingObserver() = default;
            virtual void onCandidate(std::uint32_t Ordinal, hir::DefId Decl, const SemSignatureDetail& Signature, std::span<const CallArgumentBinding> Bindings, std::optional<std::uint32_t> NextParameter) = 0;
            virtual void onSelection(std::uint32_t Ordinal) = 0;
    };

    struct DirectCallPlan;

    struct MemberLookup
    {
            core::SourceId Source;
            core::SourceLocation Operator;
            ModuleId FromModule;
            hir::TypeId ReceiverType = {};
            bool IsType = false;
            ModuleId Namespace = {};
    };

    class MemberBindingObserver
    {
        public:
            virtual ~MemberBindingObserver() = default;
            // The receiver can resolve even when the member name is incomplete.
            virtual void onMemberLookup(const SemaSession&, const MemberLookup&)
            {
            }
            virtual void onCommittedAccess(const SemaSession&, core::SourceId, const frontend::ast::MemberAccessExpr&, core::Name, const hir::MonomorphKey*, const CheckedExprResult&, const CheckedExprResult&, std::optional<hir::DefId>, const DirectCallPlan*, std::optional<hir::HirIntrinsicKind>)
            {
            }
    };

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
            const CandidateHosts* HostInstances = nullptr;
            std::function<std::optional<CheckedExprResult>(std::size_t, hir::TypeId)> CheckLambda;
            hir::TypeId QualifiedReceiverType;
    };

    struct DirectCallPlan
    {
            static constexpr std::uint32_t UseDefault = ArgBindResult::Unbound;

            const SemDeclHeader* Header = nullptr;
            const SemFunctionDetail* Detail = nullptr;
            // A signature probe discards tentative instances. Only these facts and the argument plans survive.
            hir::TypeId ProbedReturnType;
            bool ProbedConstReceiver = false;
            const hir::MonomorphKey* InstanceKey = nullptr;
            hir::ResolvedMethodRef DefaultSource;
            bool ConsumesFirstArgument = false;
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

            static void observeSignatureCandidates(const SemaSession& Session, std::span<const hir::DefId> Candidates, std::span<const frontend::ast::Argument> RawArgs, std::span<const CheckedExprResult> ProbedArgs, CallBindingObserver& Observer);

            std::optional<DirectCallPlan> resolveDirectCall(std::string_view CalleeName, std::span<const hir::DefId> Candidates, std::span<const frontend::ast::Argument> RawArgs, std::span<const CheckedExprResult> ProbedArgs, bool InComptimeContext, core::SourceId Source, core::SourceRange CallSpan, bool DiagnoseUnavailable = true, const hir::HirExpr* Receiver = nullptr, const ArgumentProbe& Probe = {}, const std::function<void()>& NoViable = {}, const GenericCallContext* GenericCtx = nullptr, CallBindingObserver* Observer = nullptr);
            std::optional<DirectCallPlan> resolveLayeredCall(std::string_view CalleeName, std::span<const std::vector<hir::DefId>> CandidateLayers, std::span<const frontend::ast::Argument> RawArgs, std::span<const CheckedExprResult> ProbedArgs, bool InComptimeContext, core::SourceId Source, core::SourceRange CallSpan, bool DiagnoseUnavailable = true, const hir::HirExpr* Receiver = nullptr, const ArgumentProbe& Probe = {}, const std::function<void()>& NoViable = {}, const GenericCallContext* GenericCtx = nullptr, std::span<const hir::DefId> PrimaryLayer = {}, CallBindingObserver* Observer = nullptr);
            std::optional<DirectCallPlan> bindContextualCandidate(hir::ResolvedMethodRef Method, std::span<const frontend::ast::Argument> Args, std::span<const CheckedExprResult> Probed, const GenericCallContext* Context, bool InComptime, core::SourceId Source, core::SourceRange Span) const;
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
