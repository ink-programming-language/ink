#ifndef INK_SEMA_SESSION_SEMA_IDS_H
#define INK_SEMA_SESSION_SEMA_IDS_H

#include "ink/core/support/hash.h"
#include "ink/core/support/index_id.h"
#include "ink/hir/hir_module.h"
#include "ink/hir/types.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>

namespace ink::sema
{
    using ModuleId = core::IndexId<struct ModuleIdTag>;

    using ScopeId = core::IndexId<struct ScopeIdTag>;

    using HygieneId = core::IndexId<struct HygieneIdTag>;

    struct HygieneMark
    {
            bool IsExpansionMark = false;
            std::uint32_t MarkValue = 0;

            constexpr bool operator==(const HygieneMark& Other) const noexcept = default;
    };

    using StageViewId = core::IndexId<struct StageViewIdTag>;

    using SyntaxRootId = core::IndexId<struct SyntaxRootIdTag>;

    struct ImportedCodeFragmentOrigin
    {
            std::array<std::uint8_t, 16> BuildUuid{};
            std::uint32_t RecordIndex = 0;
    };

    using CodeFragmentId = core::IndexId<struct CodeFragmentIdTag>;

    struct BodyLookupKey
    {
            hir::DefId OwnerDef;
            const hir::MonomorphKey* InstanceKey = nullptr;
            std::uint32_t WrapLayerDepth = 0;
            hir::SynthLifecycleTag SynthTag = hir::SynthLifecycleTag::None;

            constexpr bool operator==(const BodyLookupKey& Other) const noexcept = default;
    };

    struct BodyLookupKeyHash
    {
            std::size_t operator()(const BodyLookupKey& Key) const noexcept
            {
                std::size_t Seed = hir::DefIdHash{}(Key.OwnerDef);
                Seed = core::hashCombine(Seed, std::hash<const hir::MonomorphKey*>{}(Key.InstanceKey));
                Seed = core::hashCombine(Seed, std::hash<std::uint32_t>{}(Key.WrapLayerDepth));
                Seed = core::hashCombine(Seed, std::hash<std::uint8_t>{}(static_cast<std::uint8_t>(Key.SynthTag)));
                return Seed;
            }
    };

    struct InstantiatedDeclKey
    {
            hir::DefId Def;
            const hir::MonomorphKey* Instance = nullptr;

            constexpr bool operator==(const InstantiatedDeclKey& Other) const noexcept = default;
    };

    struct InstantiatedDeclKeyHash
    {
            std::size_t operator()(const InstantiatedDeclKey& Key) const noexcept
            {
                std::size_t Seed = hir::DefIdHash{}(Key.Def);
                Seed = core::hashCombine(Seed, std::hash<const hir::MonomorphKey*>{}(Key.Instance));
                return Seed;
            }
    };
} // namespace ink::sema

#endif
