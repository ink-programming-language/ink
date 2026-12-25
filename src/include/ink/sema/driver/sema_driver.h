#ifndef INK_SEMA_DRIVER_SEMA_DRIVER_H
#define INK_SEMA_DRIVER_SEMA_DRIVER_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/hir/hir_module.h"
#include "ink/hir/types.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sema_ids.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_set>
#include <vector>

namespace ink::sema
{
    class ReachabilityCollector;
    class RuntimeReflectPlan;
    class SemaSession;
    class SymbolMangler;
    struct PhaseServices;
    struct CompactSymbol;
    struct InstantiationTraceNode;
    struct StaticValidationItem;

    enum class SemaPhase : std::uint8_t
    {
        SessionInit = 0,
        ExpandDecls = 1,
        CheckSignaturesAndLayouts = 2,
        LowerBodiesAndFlow = 3,
        EvalGlobalsAndStaticValidate = 4,
        SealPackage = 5,
        Completed = 6,
    };

    enum class MonomorphTaskKind : std::uint8_t
    {
        FunctionOrMethod,
        NominalStaticFieldInit,
        StaticValidationHook,
        InstanceOutput,
    };

    struct PendingMonomorphTask
    {
            MonomorphTaskKind Kind = MonomorphTaskKind::FunctionOrMethod;
            const hir::MonomorphKey* Key = nullptr;
            hir::DefId SpecificMemberDef;
            ModuleId RequestorModule;
            const StaticValidationItem* ValidationItem = nullptr;
            bool ValidationOnly = false;
            std::size_t OutputGeneration = 0;
            std::uint32_t InstantiationDepth = 0;
            const InstantiationTraceNode* ParentTrace = nullptr;
            core::SourceId TriggerSource;
            core::SourceRange TriggerSpan;
    };

    struct Phase4HookKey
    {
            const StaticValidationItem* Item = nullptr;
            const hir::MonomorphKey* InstanceKey = nullptr;

            bool operator==(const Phase4HookKey& Other) const noexcept = default;
            std::size_t hash() const noexcept;
    };

    struct Phase4HookKeyHash
    {
            std::size_t operator()(const Phase4HookKey& Key) const noexcept
            {
                return Key.hash();
            }
    };

    struct ModuleScc
    {
            std::uint32_t SccIndex = 0;
            std::vector<ModuleId> Modules;
    };

    struct TargetCapabilityFailure
    {
            core::SourceId Source;
            core::SourceRange Span;
            std::string Description;
    };

    struct SemaCompileOutput
    {
            SemaCompileOutput();
            SemaCompileOutput(SemaCompileOutput&&) noexcept;
            SemaCompileOutput& operator=(SemaCompileOutput&&) noexcept;
            ~SemaCompileOutput();

            bool Succeeded = false;
            bool Cancelled = false;
            std::optional<ModuleLoadError> LoadFailure;
            std::optional<TargetCapabilityFailure> TargetFailure;
            std::vector<std::unique_ptr<hir::HirModule>> HirModules;
            std::vector<hir::HirInstanceStartupPlan> InstanceStartupPlans;
            std::unique_ptr<ReachabilityCollector> Reachability;
            std::unique_ptr<RuntimeReflectPlan> ReflectPlan;
            std::vector<CompactSymbol> CompactSymbols;
    };

    class MonomorphWorklist final
    {
        public:
            MonomorphWorklist() = default;

            bool enqueue(PendingMonomorphTask Task);
            bool empty() const noexcept;
            std::vector<PendingMonomorphTask> takeBatch(MonomorphTaskKind Kind);
            PendingMonomorphTask popNext();
            std::size_t pendingCount() const noexcept;

        private:
            struct TaskDedupKey
            {
                    MonomorphTaskKind Kind = MonomorphTaskKind::FunctionOrMethod;
                    const hir::MonomorphKey* InstanceKey = nullptr;
                    hir::DefId MemberDef;
                    const StaticValidationItem* ValidationItem = nullptr;
                    std::size_t OutputGeneration = 0;

                    bool operator==(const TaskDedupKey& Other) const noexcept = default;
                    std::size_t hash() const noexcept;
            };

            struct TaskDedupKeyHash
            {
                    std::size_t operator()(const TaskDedupKey& Key) const noexcept
                    {
                        return Key.hash();
                    }
            };

            std::deque<PendingMonomorphTask> Queue;
            std::unordered_set<TaskDedupKey, TaskDedupKeyHash> Enqueued;
    };

    class SemaDriver final
    {
        public:
            explicit SemaDriver(SemaSession& Session);
            ~SemaDriver();

            SemaDriver(const SemaDriver&) = delete;
            SemaDriver& operator=(const SemaDriver&) = delete;

            SemaCompileOutput compilePackage(std::span<const ModuleId> PackageModules);
            const SymbolMangler& mangler() const noexcept;
            SemaPhase currentPhase() const noexcept;
            const hir::HirFuncBody* demandLowerConcreteFunction(const BodyLookupKey& Key, core::SourceId TriggerSource, core::SourceRange TriggerSpan);

        private:
            SemaCompileOutput compilePackageImpl(std::span<const ModuleId> PackageModules);

            bool runPhase0InitializeSession(std::span<const ModuleId> PackageModules, std::vector<ModuleScc>& OutSccs);
            bool runPhase1ExpandDecls(const ModuleScc& Scc);
            bool runPhase2CheckSignatures(const ModuleScc& Scc);
            bool runPhase3LowerBodies(const ModuleScc& Scc);
            bool runPhase4EvalAndValidate(const ModuleScc& Scc);
            bool runPhase5SealPackage(std::span<const ModuleId> PackageModules, SemaCompileOutput& Output);
            bool checkCancelled(SemaCompileOutput& Output) const noexcept;
            bool checkLoadFailure(SemaCompileOutput& Output) const noexcept;

            SemaSession& Session;
            std::unique_ptr<PhaseServices> Services;
            SemaPhase CurrentPhase = SemaPhase::SessionInit;
            MonomorphWorklist FunctionWorklist;
            MonomorphWorklist Phase4DeferredWorklist;
            std::unordered_map<std::uint32_t, std::unique_ptr<hir::HirModule>> HirModulesById;
    };
} // namespace ink::sema

#endif
