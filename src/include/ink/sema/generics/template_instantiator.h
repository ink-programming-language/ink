#ifndef INK_SEMA_GENERICS_TEMPLATE_INSTANTIATOR_H
#define INK_SEMA_GENERICS_TEMPLATE_INSTANTIATOR_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/frontend/ast/ast_common.h"
#include "ink/hir/hir_module.h"
#include "ink/hir/types.h"
#include "ink/sema/generics/generic_deducer.h"
#include "ink/sema/session/query_key.h"
#include "ink/sema/session/sema_ids.h"
#include "ink/sema/session/sema_records.h"
#include "ink/sema/session/sema_services.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <functional>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ink::sema
{
    class SemaSession;
    class TypeResolver;
    class FfiValidator;
    struct SemFunctionDetail;

    struct InstantiationTraceNode
    {
            hir::DefId TemplateDef;
            const hir::MonomorphKey* Key = nullptr;
            std::uint32_t Depth = 0;
            const InstantiationTraceNode* Parent = nullptr;
            core::SourceId UseSource;
            core::SourceRange UseSpan;
    };

    struct NominalInstanceCacheKey
    {
            hir::DefId NominalDef;
            const hir::MonomorphKey* InstanceOrEnclosingKey = nullptr;

            bool operator==(const NominalInstanceCacheKey& Other) const noexcept = default;
    };

    struct NominalInstanceCacheKeyHash
    {
            std::size_t operator()(const NominalInstanceCacheKey& Key) const noexcept;
    };

    struct InstantiatorHooks
    {
            std::function<bool(hir::DefId, const hir::MonomorphKey*, ScopeId, const TemplateSkeleton&)> ExpandContainer;
            std::function<bool(hir::DefId, const hir::MonomorphKey*)> CheckNominalInstance;
            std::function<bool(hir::DefId, const hir::MonomorphKey*)> ResolveFuncSignature;
            std::function<const hir::HirFuncBody*(hir::DefId, const hir::MonomorphKey*, core::SourceId, core::SourceRange)> LowerFunctionBody;
            std::function<void(hir::DefId, const hir::MonomorphKey*, std::uint32_t, const InstantiationTraceNode*, core::SourceId, core::SourceRange)> EnqueueFunctionWork;
            std::function<void(hir::DefId, const hir::MonomorphKey*, core::SourceId, core::SourceRange)> EnqueueStaticFieldWork;
    };

    class TemplateInstantiator final
    {
        public:
            TemplateInstantiator(SemaSession& Session, TypeResolver& Types, const SemaServices& Services);

            void setHooks(InstantiatorHooks NewHooks);

            const hir::MonomorphKey* internMonomorphKey(const hir::MonomorphKey* ParentInstance, hir::DefId TemplateDef, std::span<const hir::GenericArg> CanonicalArgs, std::span<const hir::ForwardMode> ForwardModes = {});

            std::expected<const InstantiationTraceNode*, core::Diagnostic> pushAliasDepthFrame(hir::DefId AliasDef, const hir::MonomorphKey* Key, core::SourceId UseSource, core::SourceRange UseSpan);
            std::expected<const InstantiationTraceNode*, core::Diagnostic> pushDelegationDepthFrame(hir::DefId CtorDef, const hir::MonomorphKey* Key, core::SourceId UseSource, core::SourceRange UseSpan);
            void popDepthFrame(const InstantiationTraceNode* SavedParent) noexcept;

            ExpansionResult<hir::TypeId> instantiateNominalType(hir::DefId NominalDef, const hir::MonomorphKey& Key, ModuleId RequestorModule, core::SourceId UseSource, core::SourceRange UseSpan, bool IsSfinaeContext = false);
            ExpansionResult<hir::TypeId> instantiateTypeAlias(hir::DefId AliasDef, const hir::MonomorphKey& Key, ModuleId RequestorModule, core::SourceId UseSource, core::SourceRange UseSpan, bool IsSfinaeContext = false);
            ExpansionResult<const hir::HirFuncBody*> instantiateFunction(hir::DefId FuncDef, const hir::MonomorphKey& Key, ModuleId RequestorModule, std::uint32_t BaseDepth, const InstantiationTraceNode* BaseTrace, core::SourceId UseSource, core::SourceRange UseSpan);
            ExpansionResult<const SemFunctionDetail*> instantiateFunctionSignature(hir::DefId FuncDef, const hir::MonomorphKey& Key, ModuleId RequestorModule, core::SourceId UseSource, core::SourceRange UseSpan, bool IsSfinaeContext = false);
            ExpansionResult<const ExpandedContainer*> instantiateExtend(hir::DefId ExtendDef, const hir::MonomorphKey& Key, hir::TypeId ConcreteHostType, ModuleId RequestorModule, core::SourceId UseSource, core::SourceRange UseSpan, bool IsSfinaeContext = false);

            // Bind all chained MonomorphKey template args into a fresh scope parented at DefScope.
            ScopeId createSubstitutionScope(const TemplateSkeleton& Skeleton, const hir::MonomorphKey& Key) const;

            void invalidateInstanceCaches(const QueryKey& ChangedRoot) noexcept;

            std::uint32_t currentDepth() const noexcept;
            const InstantiationTraceNode* currentTraceNode() const noexcept;

            GenericDeducer& deducer() noexcept
            {
                return Deducer;
            }

            const GenericDeducer& deducer() const noexcept
            {
                return Deducer;
            }

        private:
            ExpansionResult<ScopeId> checkSubstitution(const TemplateSkeleton& Skeleton, const hir::MonomorphKey& Key, const SemDeclHeader& Header, core::SourceId Source, core::SourceRange Span, bool IsSfinaeContext);
            std::expected<const InstantiationTraceNode*, core::Diagnostic> enterInstantiation(hir::DefId Def, const hir::MonomorphKey* Key, core::SourceId Source, core::SourceRange Span, std::uint32_t BaseDepth = 0U, const InstantiationTraceNode* BaseTrace = nullptr);
            std::expected<const InstantiationTraceNode*, core::Diagnostic> pushDepthFrame(hir::DefId TemplateDef, const hir::MonomorphKey* Key, core::SourceId UseSource, core::SourceRange UseSpan, std::uint32_t BaseDepthOverride = 0U, const InstantiationTraceNode* BaseParentOverride = nullptr);
            void attachTraceNotes(core::Diagnostic& Diag, const InstantiationTraceNode* Node) const;

            SemaSession& Session;
            TypeResolver& Types;
            const SemaServices& Services;
            InstantiatorHooks Hooks;
            GenericDeducer Deducer;
            std::deque<InstantiationTraceNode> TraceNodes;
            const InstantiationTraceNode* ActiveTraceNode = nullptr;
            // TypeTable owns the identity and the session owns completed results.
            // Only incomplete reservations need local state for recursive lookups.
            enum class NominalProgress : std::uint8_t
            {
                Checking,
                Retry,
            };
            std::unordered_map<NominalInstanceCacheKey, NominalProgress, NominalInstanceCacheKeyHash> PendingTypes;
    };
} // namespace ink::sema

#endif
