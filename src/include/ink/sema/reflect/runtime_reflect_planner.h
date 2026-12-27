#ifndef INK_SEMA_REFLECT_RUNTIME_REFLECT_PLANNER_H
#define INK_SEMA_REFLECT_RUNTIME_REFLECT_PLANNER_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/hir/types.h"
#include "ink/sema/reflect/runtime_reflect_plan.h"
#include "ink/sema/session/sema_records.h"

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <unordered_set>
#include <vector>

namespace ink::sema
{
    class SemaSession;

    struct PlannedTypeEntry
    {
            hir::TypeId Type;
            ReflectMetadataLinkage Linkage = ReflectMetadataLinkage::LocalInternal;
    };

    class RuntimeReflectPlanner final
    {
        public:
            explicit RuntimeReflectPlanner(SemaSession& Session) noexcept;

            // Build immutable RuntimeReflectPlan for Phase 5 sealing.
            // Emits diagnostic and returns nullptr without publishing a partial plan on failure (e.g. INK-S0948).
            std::unique_ptr<RuntimeReflectPlan> buildPlan(std::span<const PlannedTypeEntry> RuntimeTypes, std::span<const PlannedTypeEntry> ReflectTypes, std::optional<std::uint64_t> NameLimitOverride = std::nullopt) const;

            // Check whether a concrete nominal type produces runtime #[reflect] metadata.
            static bool typeHasReflectMetadata(const SemaSession& Session, hir::TypeId Type) noexcept;

        private:
            TypeDescRecord buildTypeDesc(hir::TypeId Type, ReflectMetadataLinkage Linkage, bool HasRttiMetadata) const;
            std::expected<RuntimeTypeMetadataRecord, core::Diagnostic> buildTypeMetadata(hir::TypeId Type, ReflectMetadataLinkage Linkage, const std::unordered_set<hir::TypeId>& ReflectTypeSet, std::optional<std::uint64_t> NameLimitOverride) const;
            std::vector<RuntimeTagRecord> collectRuntimeTags(std::span<const AppliedAttribute> Attrs, RuntimeTagTargetKind TargetKind, std::span<const std::uint8_t> TargetIdentityKeyBytes, const std::unordered_set<hir::TypeId>& ReflectTypeSet) const;

            SemaSession& Session;
    };
} // namespace ink::sema

#endif
