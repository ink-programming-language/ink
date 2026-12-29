#ifndef INK_SEMA_RESOLVE_EXTEND_REGISTRY_H
#define INK_SEMA_RESOLVE_EXTEND_REGISTRY_H

#include "ink/hir/types.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sema_ids.h"

#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

namespace ink::sema
{
    class SemaSession;

    class ExtendRegistry final
    {
        public:
            explicit ExtendRegistry(SemaSession& Session);

            void registerOwnedExtension(ModuleId OwnerModule, hir::DefId ExtendDef);
            void rollbackOwnedExtensions(ModuleId OwnerModule, std::size_t PreviousCount);
            void activateModuleExtensions(ModuleId ImporterModule, ModuleId SourceModule);
            void replaceActivatedSources(ModuleId ImporterModule, std::vector<ModuleId> Sources);
            std::expected<std::vector<hir::DefId>, ModuleLoadError> visibleExtensionsFor(ModuleId QueryingModule, std::optional<ModuleId> TemplateDefModule);
            std::vector<hir::DefId> loadedVisibleExtensionsFor(ModuleId QueryingModule, std::optional<ModuleId> TemplateDefModule = std::nullopt) const;
            std::span<const hir::DefId> ownedExtensionsOf(ModuleId OwnerModule) const noexcept;
            std::span<const ModuleId> activatedSourcesOf(ModuleId ImporterModule) const noexcept;

        private:
            SemaSession& Session;
            std::unordered_map<std::uint32_t, std::vector<hir::DefId>> OwnedByModule;
            std::unordered_map<std::uint32_t, std::vector<ModuleId>> ActivatedSourcesByModule;
    };
} // namespace ink::sema

#endif
