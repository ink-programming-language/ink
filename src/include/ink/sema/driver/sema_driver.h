#ifndef INK_SEMA_DRIVER_SEMA_DRIVER_H
#define INK_SEMA_DRIVER_SEMA_DRIVER_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/hir/hir_module.h"
#include "ink/hir/types.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sema_ids.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace ink::sema
{
    class ReachabilityCollector;
    class RuntimeReflectPlan;
    class SemaSession;
    class SymbolMangler;
    class BuiltinAttrDecoder;
    class FfiValidator;
    class DeclExpander;
    class TypeResolver;
    class ComptimeEvaluator;
    class TypeChecker;
    class MemberBindingObserver;
    struct SemaServices;
    struct PhaseServices;
    struct CompactSymbol;
    struct ExplicitLinkSymbol;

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

            [[nodiscard]] bool belongsTo(const SemaSession& Session) const noexcept
            {
                return Owner == &Session;
            }

            bool Succeeded = false;
            bool Cancelled = false;
            std::optional<ModuleLoadError> LoadFailure;
            std::optional<TargetCapabilityFailure> TargetFailure;
            std::vector<std::unique_ptr<hir::HirModule>> HirModules;
            std::vector<hir::HirInstanceStartupPlan> InstanceStartupPlans;
            std::unique_ptr<ReachabilityCollector> Reachability;
            std::unique_ptr<RuntimeReflectPlan> ReflectPlan;
            std::vector<CompactSymbol> CompactSymbols;
            std::vector<ExplicitLinkSymbol> ExplicitSymbols;

        private:
            friend class SemaDriver;

            // Replacing the reachability index cannot transfer the session-local IDs in the rest of this output.
            const SemaSession* Owner = nullptr;
    };

    // References to the configured passes are valid for the lifetime of this driver.
    struct SemaPasses
    {
            BuiltinAttrDecoder& AttrDecoder;
            FfiValidator& Ffi;
            DeclExpander& Expander;
            const SemaServices& Services;
            TypeResolver& Types;
            ComptimeEvaluator& Evaluator;
            TypeChecker& Checker;
    };

    class SemaDriver final
    {
        public:
            explicit SemaDriver(SemaSession& Session);
            ~SemaDriver();

            SemaDriver(const SemaDriver&) = delete;
            SemaDriver& operator=(const SemaDriver&) = delete;

            SemaCompileOutput compilePackage(std::span<const ModuleId> PackageModules);
            static SemaCompileOutput sealSyntheticPackage(SemaSession& Session, std::span<const ModuleId> PackageModules, std::vector<std::unique_ptr<hir::HirModule>> HirModules);
            const SymbolMangler& mangler() const noexcept;
            SemaPhase currentPhase() const noexcept;
            SemaPasses passes() noexcept;
            void setMemberBindingObserver(MemberBindingObserver* Observer) noexcept;

        private:
            using HirModuleMap = std::unordered_map<ModuleId, std::unique_ptr<hir::HirModule>>;

            SemaCompileOutput compilePackageImpl(std::span<const ModuleId> PackageModules);

            bool runPhase0InitializeSession(std::span<const ModuleId> PackageModules, std::vector<ModuleScc>& OutSccs);
            bool runPhase1ExpandDecls(const ModuleScc& Scc);
            bool runPhase2CheckSignatures(const ModuleScc& Scc);
            bool drainFunctionWorklist(ModuleId FallbackModule, HirModuleMap& HirModulesById);
            bool drainDeferredWork(ModuleId FallbackModule, HirModuleMap& HirModulesById);
            bool runPhase3LowerBodies(const ModuleScc& Scc, HirModuleMap& HirModulesById);
            bool runPhase4EvalAndValidate(const ModuleScc& Scc, HirModuleMap& HirModulesById);
            bool runPhase5SealPackage(std::span<const ModuleId> PackageModules, HirModuleMap& HirModulesById, SemaCompileOutput& Output);
            bool shouldStop(SemaCompileOutput& Output) const noexcept;

            SemaSession& Session;
            std::unique_ptr<PhaseServices> Services;
            SemaPhase CurrentPhase = SemaPhase::SessionInit;
    };
} // namespace ink::sema

#endif
