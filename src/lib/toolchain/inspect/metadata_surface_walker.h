#ifndef INK_TOOLCHAIN_INSPECT_METADATA_SURFACE_WALKER_H
#define INK_TOOLCHAIN_INSPECT_METADATA_SURFACE_WALKER_H

#include "ink/hir/types.h"
#include "ink/inkmeta/meta_format.h"
#include "ink/inkmeta/package_metadata_store.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_session.h"

#include <expected>
#include <optional>
#include <string>
#include <string_view>

namespace ink::toolchain::inspect::detail
{
    inline bool isInspectableNominalKind(sema::SemDeclKind Kind) noexcept
    {
        return Kind == sema::SemDeclKind::Struct || Kind == sema::SemDeclKind::Class || Kind == sema::SemDeclKind::Union || Kind == sema::SemDeclKind::Enum || Kind == sema::SemDeclKind::Interface;
    }

    inline hir::TypeId internNominalForInspection(sema::SemaSession& Session, hir::DefId Def, sema::SemDeclKind Kind)
    {
        hir::TypeFlags InitFlags = hir::TypeFlags::None;
        if (Kind == sema::SemDeclKind::Class)
        {
            InitFlags = hir::TypeFlags::IsClass;
        }
        else if (Kind == sema::SemDeclKind::Interface)
        {
            InitFlags = hir::TypeFlags::IsInterface;
        }
        return Session.typeTable().findNominal(Def).value_or(Session.typeTable().internNominal(Def, InitFlags));
    }

    // Walks every exported declaration in every module belonging to TargetStore's package.
    // Callback signature: std::expected<void, inkmeta::MetaError>(sema::ModuleInterface&, hir::DefId, const sema::SemDeclHeader*)
    template <typename Fn>
    std::expected<void, inkmeta::MetaError> forEachPackageExportedDecl(sema::SemaSession& Session, const inkmeta::PackageMetadataStore& TargetStore, const std::optional<std::string>& FilterModulePath, bool FailOnHeaderLoadError, Fn&& Callback)
    {
        for (std::size_t I = 0U; I < Session.moduleCount(); ++I)
        {
            sema::ModuleInterface* Mod = Session.getModule(sema::ModuleId{static_cast<std::uint32_t>(I)});
            if (Mod == nullptr || Mod->packageName() != TargetStore.packageName())
            {
                continue;
            }
            if (FilterModulePath.has_value() && Mod->canonicalPath() != *FilterModulePath)
            {
                continue;
            }
            auto Exported = Mod->allExportedDecls();
            if (!Exported)
            {
                return std::unexpected(inkmeta::MetaError{inkmeta::MetaErrorKind::InvalidRecordPayload, Exported.error().Message, std::string(TargetStore.artifactPath())});
            }
            for (const hir::DefId Def : *Exported)
            {
                auto HdrRes = Mod->loadDeclHeader(Def);
                if (!HdrRes)
                {
                    if (FailOnHeaderLoadError)
                    {
                        return std::unexpected(inkmeta::MetaError{inkmeta::MetaErrorKind::InvalidRecordPayload, HdrRes.error().Message, std::string(TargetStore.artifactPath())});
                    }
                    continue;
                }
                if (auto Step = Callback(*Mod, Def, *HdrRes); !Step)
                {
                    return std::unexpected(std::move(Step.error()));
                }
            }
        }
        return {};
    }
} // namespace ink::toolchain::inspect::detail

#endif
