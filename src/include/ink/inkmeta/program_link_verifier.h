#ifndef INK_INKMETA_PROGRAM_LINK_VERIFIER_H
#define INK_INKMETA_PROGRAM_LINK_VERIFIER_H

#include "ink/hir/target_abi.h"
#include "ink/inkmeta/build_types.h"
#include "ink/inkmeta/package_metadata_store.h"
#include "ink/sema/emission/init_hook_scheduler.h"
#include "ink/target/target_context.h"

#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace ink::inkmeta
{
    struct ProgramLinkConflict
    {
            std::string Context;
            std::string Description;
    };

    class ProgramLinkVerifier final
    {
        public:
            // Deterministic physical contract encoding using hir::TargetAbiClassifier without LLVM.
            static std::vector<std::uint8_t> encodeFunctionPhysicalContract(const hir::PhysicalFuncAbi& Abi, const hir::TypeTable& Types, const hir::LayoutTable& Layouts, const sema::TypeKeyEncoder* KeyEncoder = nullptr);
            static std::vector<std::uint8_t> encodeDataPhysicalContract(std::span<const std::uint8_t> TypeKey, const hir::TypeLayout* Layout, bool IsReadonly, const sema::TypeKeyEncoder* KeyEncoder = nullptr);

            static std::expected<std::vector<std::uint8_t>, MetaError> recoverPhysicalContract(PackageMetadataStore& Store, LocalRef RuntimeSymbolRef, const target::TargetContext& Target);
            static std::expected<void, std::variant<MetaError, ProgramLinkConflict>> verify(PackageStoreRegistry& ParticipatingPackages, const target::TargetContext& Target, std::span<const CompilerSupportRef> AdditionalSupport = {}, bool RequirePic = false);
            static std::expected<sema::ProgramStartupPlan, std::variant<MetaError, core::Diagnostic>> scheduleProgramStartup(std::span<PackageMetadataStore* const> Stores);
    };
} // namespace ink::inkmeta

#endif
