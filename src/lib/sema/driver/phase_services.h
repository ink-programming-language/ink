#ifndef INK_LIB_SEMA_DRIVER_PHASE_SERVICES_H
#define INK_LIB_SEMA_DRIVER_PHASE_SERVICES_H

#include "ink/sema/check/type_checker.h"
#include "ink/sema/comptime/comptime_evaluator.h"
#include "ink/sema/expand/attribute_resolver.h"
#include "ink/sema/expand/decl_expander.h"
#include "ink/sema/expand/decorator_engine.h"
#include "ink/sema/generics/template_instantiator.h"
#include "ink/sema/generics/template_phase1.h"
#include "ink/sema/resolve/visibility_checker.h"
#include "ink/sema/types/nominal_checker.h"
#include "ink/sema/types/symbol_mangler.h"
#include "ink/sema/types/type_key_encoder.h"
#include "ink/sema/types/type_resolver.h"

#include <deque>
#include <unordered_set>
#include <vector>

namespace ink::sema
{
    struct CandidateDiagnostics;

    struct MonomorphWorkItem
    {
            hir::DefId FuncDef;
            const hir::MonomorphKey* InstanceKey = nullptr;
            std::uint32_t BaseDepth = 0;
            const InstantiationTraceNode* BaseTrace = nullptr;
            core::SourceId UseSource;
            core::SourceRange UseSpan;
    };

    struct GenericStaticFieldWorkItem
    {
            hir::DefId FieldDef;
            const hir::MonomorphKey* InstanceKey = nullptr;
            core::SourceId UseSource;
            core::SourceRange UseSpan;
    };

    struct StaticValidationWorkItem
    {
            const StaticValidationItem* Item = nullptr;
            const hir::MonomorphKey* InstanceKey = nullptr;
    };

    struct InstanceOutputWorkItem
    {
            const hir::MonomorphKey* HostKey = nullptr;
            std::size_t Generation = 0;
            ModuleId RequestorModule;
    };

    struct InstanceOutputWorkKey
    {
            const hir::MonomorphKey* HostKey = nullptr;
            std::size_t Generation = 0;

            bool operator==(const InstanceOutputWorkKey&) const noexcept = default;
    };

    struct InstanceOutputWorkKeyHash
    {
            std::size_t operator()(const InstanceOutputWorkKey& Key) const noexcept;
    };

    struct Phase4ValidationKey
    {
            const StaticValidationItem* Item = nullptr;
            const hir::MonomorphKey* InstanceKey = nullptr;

            bool operator==(const Phase4ValidationKey&) const noexcept = default;
    };

    struct Phase4ValidationKeyHash
    {
            std::size_t operator()(const Phase4ValidationKey& Key) const noexcept;
    };

    // One stable owner per driver. Only attribute arguments re-enter expression
    // checking, through a restricted evaluator bound after all services exist.
    struct PhaseServices final
    {
            explicit PhaseServices(SemaSession& Session);
            ~PhaseServices();

            PhaseServices(const PhaseServices&) = delete;
            PhaseServices& operator=(const PhaseServices&) = delete;

            bool probeMetaArguments(const std::optional<std::span<const frontend::ast::Argument>>& Args, ScopeId LookupScope, core::SourceId Source, std::vector<CallArgCandidateView>& Views);
            void enqueueRequiredMethods(hir::DefId NominalDef, const hir::MonomorphKey* InstanceKey);
            void enqueueFunction(hir::DefId FuncDef, const hir::MonomorphKey* InstanceKey, std::uint32_t BaseDepth, const InstantiationTraceNode* BaseTrace, core::SourceId Source, core::SourceRange Span);
            void enqueueStaticField(hir::DefId FieldDef, const hir::MonomorphKey* InstanceKey, core::SourceId Source, core::SourceRange Span);
            void enqueueTemplateValidations(hir::DefId Def, const hir::MonomorphKey* InstanceKey);
            void enqueueValidation(const StaticValidationItem* Item, const hir::MonomorphKey* InstanceKey);
            void enqueueInstanceOutput(const hir::MonomorphKey* HostKey, std::size_t Generation, ModuleId RequestorModule);
            void finishCandidateTasks(const CandidateDiagnostics* Candidate, bool Selected);
            hir::TypeId instantiateGenericTypeFromArgs(hir::DefId TargetDef, std::span<const frontend::ast::GenericArg> Args, ScopeId Scope, core::SourceId Source, core::SourceRange Span, bool IsSfinae);

            SemaSession& Session;
            SemaSession::DriverCallbacks Callbacks;
            BuiltinAttrDecoder AttrDecoder{Session};
            LayoutCalculator Layouts{Session};
            FfiValidator Ffi{Session};
            AttributeResolver AttrResolver;
            ComptimeEvaluator Evaluator{Session};
            DecoratorEngine Decorators{Session, Evaluator};
            DeclExpander Expander{Session, Evaluator, AttrResolver, AttrDecoder};
            const SemaServices Services;
            TypeResolver Types{Session, Services, Ffi, Layouts};
            TemplatePhase1Checker Phase1{Session, Types, Services};
            TemplateInstantiator Instantiator{Session, Types, Services};
            OverloadCoexistenceChecker OverloadChecker{Session};
            VisibilityChecker Visibility{Session};
            TypeKeyEncoder TypeKeys{Session};
            SymbolMangler Mangler{Session, TypeKeys};
            TypeChecker Checker{Session, Types, Layouts, Ffi, AttrResolver, &Evaluator};
            std::deque<MonomorphWorkItem> FunctionWorklist;
            std::unordered_set<InstantiatedDeclKey, InstantiatedDeclKeyHash> QueuedFunctions;
            std::deque<GenericStaticFieldWorkItem> StaticFieldWorklist;
            std::unordered_set<InstantiatedDeclKey, InstantiatedDeclKeyHash> QueuedStaticFields;
            std::deque<StaticValidationWorkItem> ValidationWorklist;
            std::unordered_set<Phase4ValidationKey, Phase4ValidationKeyHash> QueuedValidations;
            std::unordered_set<Phase4ValidationKey, Phase4ValidationKeyHash> ExecutedValidations;
            std::deque<InstanceOutputWorkItem> InstanceOutputWorklist;
            std::unordered_set<InstanceOutputWorkKey, InstanceOutputWorkKeyHash> QueuedInstanceOutputs;

            struct StagedCandidateTasks
            {
                    std::vector<MonomorphWorkItem> Functions;
                    std::vector<GenericStaticFieldWorkItem> StaticFields;
                    std::vector<StaticValidationWorkItem> Validations;
                    std::vector<InstanceOutputWorkItem> InstanceOutputs;
            };
            std::unordered_map<const CandidateDiagnostics*, StagedCandidateTasks> CandidateTasks;
    };
} // namespace ink::sema

#endif
