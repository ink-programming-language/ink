#include "ink/sema/resolve/extend_registry.h"

#include "ink/core/support/expected.h"
#include "ink/core/support/macro_utils.h"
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
        auto& Owned = OwnedByModule[OwnerModule.Index];
        if (!std::ranges::contains(Owned, ExtendDef))
        {
            Owned.push_back(ExtendDef);
        }
    }

    void ExtendRegistry::rollbackOwnedExtensions(ModuleId OwnerModule, std::size_t PreviousCount)
    {
        if (const auto Found = OwnedByModule.find(OwnerModule.Index); Found != OwnedByModule.end() && PreviousCount < Found->second.size())
        {
            Found->second.resize(PreviousCount);
        }
    }

    void ExtendRegistry::activateModuleExtensions(ModuleId ImporterModule, ModuleId SourceModule)
    {
        auto& Sources = ActivatedSourcesByModule[ImporterModule.Index];
        if (!std::ranges::contains(Sources, SourceModule))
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
                    INK_TRY_ASSIGN(const auto Extends, Mod->ownedPublicExtensions());
                    Result.insert(Result.end(), Extends.begin(), Extends.end());
                }
            }
        }
        return Result;
    }

    std::vector<hir::DefId> ExtendRegistry::loadedVisibleExtensionsFor(ModuleId QueryingModule, std::optional<ModuleId> TemplateDefModule) const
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
                const auto Owned = ownedExtensionsOf(SourceModId);
                if (!Owned.empty())
                {
                    for (const hir::DefId ExtDef : Owned)
                    {
                        const auto* Hdr = Session.findLoadedDeclHeader(ExtDef);
                        if (Hdr == nullptr || Hdr->Visibility == frontend::ast::VisibilityKind::Public)
                        {
                            Result.push_back(ExtDef);
                        }
                    }
                    continue;
                }
                for (const auto& Hdr : Session.declHeadersInModule(SourceModId))
                {
                    if (Hdr.Kind == SemDeclKind::Extend && Hdr.Visibility == frontend::ast::VisibilityKind::Public)
                    {
                        Result.push_back(Hdr.Def);
                    }
                }
            }
        }
        return Result;
    }

    std::span<const hir::DefId> ExtendRegistry::ownedExtensionsOf(ModuleId OwnerModule) const noexcept
    {
        const auto Found = OwnedByModule.find(OwnerModule.Index);
        INK_RETURN_IF(Found == OwnedByModule.end(), {});
        return Found->second;
    }

    std::span<const ModuleId> ExtendRegistry::activatedSourcesOf(ModuleId ImporterModule) const noexcept
    {
        const auto Found = ActivatedSourcesByModule.find(ImporterModule.Index);
        INK_RETURN_IF(Found == ActivatedSourcesByModule.end(), {});
        return Found->second;
    }
} // namespace ink::sema
