#ifndef INK_SEMA_EMISSION_INIT_HOOK_SCHEDULER_H
#define INK_SEMA_EMISSION_INIT_HOOK_SCHEDULER_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/hir/hir_module.h"
#include "ink/hir/types.h"
#include "ink/sema/emission/program_startup.h"
#include "ink/sema/session/sema_ids.h"

#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ink::sema
{
    class SemaSession;

    struct InitHookCandidate
    {
            hir::DefId FuncDef;
            ModuleId OwnerModule;
            std::int64_t Priority = 0;
            std::uint32_t ExpandedOrder = 0;
            core::SourceId Source;
            core::SourceRange Span;
    };

    struct ProgramStartupPlan
    {
            std::vector<ProgramStaticExitDesc> StaticExits;
            std::vector<std::string> NegativeInitHooks;
            std::vector<std::string> ModuleDynamicGlobalInits;
            std::vector<std::string> NonNegativeInitHooks;
    };

    struct DynamicInitCandidate
    {
            const hir::HirGlobalVar* Global = nullptr;
            std::vector<std::uint32_t> Path;
    };

    class InitHookScheduler final
    {
        public:
            explicit InitHookScheduler(const SemaSession& Session);

            std::expected<void, core::Diagnostic> buildModuleDynamicInitEntries(hir::HirModule& Module, std::span<const DynamicInitCandidate> Candidates) const;
            std::expected<std::vector<hir::HirInitHookEntry>, core::Diagnostic> validateAndCollectPackageInitHooks(std::span<const ModuleId> PackageModules, std::span<const InitHookCandidate> Candidates, std::span<const hir::HirInstanceStartupPlan> InstanceStartups) const;
            static std::expected<ProgramStartupPlan, core::Diagnostic> scheduleProgramStartup(std::span<const ProgramInitHookDesc> AllHooks, std::span<const ProgramModuleDynamicInitDesc> AllDynamicInits, std::span<const ProgramModuleDepDesc> AllModuleEdges, std::span<const ProgramInstanceStartupDesc> AllInstanceStartups, std::span<const ProgramStaticExitDesc> AllStaticExits);
            static int compareCanonicalModuleSegments(std::string_view LeftPath, std::string_view RightPath) noexcept;

        private:
            const SemaSession& Session;
    };
} // namespace ink::sema

#endif
