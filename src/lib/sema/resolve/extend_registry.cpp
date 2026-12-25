#include "ink/sema/resolve/extend_registry.h"

#include "ink/sema/session/sema_session.h"

#include <algorithm>

namespace ink::sema
{
    ExtendRegistry::ExtendRegistry(SemaSession& Session)
        : Session(Session)
    {
    }

    void ExtendRegistry::registerOwnedExtension(ModuleId OwnerModule, hir::DefId ExtendDef)
    {
        OwnedByModule[OwnerModule.Index].push_back(ExtendDef);
    }

    void ExtendRegistry::activateModuleExtensions(ModuleId ImporterModule, ModuleId SourceModule)
    {
        auto& Sources = ActivatedSourcesByModule[ImporterModule.Index];
        if (std::ranges::find(Sources, SourceModule) == Sources.end())
        {
            Sources.push_back(SourceModule);
        }
    }

    void ExtendRegistry::replaceActivatedSources(ModuleId ImporterModule, std::vector<ModuleId> Sources)
    {
        ActivatedSourcesByModule[ImporterModule.Index] = std::move(Sources);
    }

    std::expected<std::vector<hir::DefId>, ModuleLoadError> ExtendRegistry::visibleExtensionsFor(ModuleId QueryingModule, std::optional<ModuleId> TemplateDefModule)
    {
        const ModuleId EffectiveModule = TemplateDefModule.value_or(QueryingModule);
        std::vector<hir::DefId> Result;
        if (const auto OwnedIt = OwnedByModule.find(EffectiveModule.Index); OwnedIt != OwnedByModule.end())
        {
            Result.insert(Result.end(), OwnedIt->second.begin(), OwnedIt->second.end());
        }
        if (const auto ActIt = ActivatedSourcesByModule.find(EffectiveModule.Index); ActIt != ActivatedSourcesByModule.end())
        {
            for (ModuleId SourceModId : ActIt->second)
            {
                if (ModuleInterface* Mod = Session.getModule(SourceModId))
                {
                    auto Extends = Mod->ownedPublicExtensions();
                    if (!Extends.has_value())
                    {
                        Session.recordModuleLoadFailure(Extends.error());
                        return std::unexpected(Extends.error());
                    }
                    Result.insert(Result.end(), Extends->begin(), Extends->end());
                }
            }
        }
        return Result;
    }

    std::span<const hir::DefId> ExtendRegistry::ownedExtensionsOf(ModuleId OwnerModule) const noexcept
    {
        const auto Found = OwnedByModule.find(OwnerModule.Index);
        return Found != OwnedByModule.end() ? std::span<const hir::DefId>(Found->second) : std::span<const hir::DefId>{};
    }
} // namespace ink::sema
