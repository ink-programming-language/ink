#ifndef INK_INKMETA_MANIFEST_LITE_H
#define INK_INKMETA_MANIFEST_LITE_H

#include "ink/core/support/sha256.h"
#include "ink/inkmeta/build_types.h"
#include "ink/inkmeta/container_reader.h"
#include "ink/inkmeta/meta_format.h"
#include "ink/target/target_context.h"

#include <array>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace ink::inkmeta
{
    struct DependentPackageLite
    {
            std::string PackageName;
            std::string PackageSemVer;
            std::array<std::uint8_t, 16> BuildUuid{};
            bool IsDirect = false;
            std::optional<std::string> ResourceRootRelPath;
    };

    struct PackageManifestLite
    {
            std::string PackageName;
            std::string PackageSemVer;
            std::array<std::uint8_t, 16> BuildUuid{};
            std::string ToolchainVer;
            std::string SemanticsVer;
            std::uint32_t TypeKeyVer = CurrentTypeKeyVer;
            std::uint32_t TableAbiVer = CurrentTableAbiVer;
            std::uint32_t InkCallAbiVersion = CurrentInkCallAbiVersion;
            std::string BootstrapModeName;
            target::TargetArch Arch = target::TargetArch::Unknown;
            target::TargetOS OS = target::TargetOS::Unknown;
            target::TargetBackend Backend = target::TargetBackend::AOT;
            std::string AbiEnvironment;
            std::vector<std::string> AbiFlags;
            std::uint32_t PointerBits = 64U;
            std::uint32_t CIntBitWidth = 32U;
            bool SupportsCVariadic = true;
            std::uint64_t MaxAlignment = 8192U;
            target::ByteOrder Order = target::ByteOrder::LittleEndian;
            std::optional<core::Sha256Digest> PreprocEnvDigest;
            std::vector<std::pair<std::string, bool>> EffectiveFeatures;
            bool AllowComptimeAbsIo = false;
            bool AllowComptimeOutsideIo = false;
            std::string ResourceRootBase;
            std::vector<LocalRef> ModuleHeaderRefs;
            std::vector<LocalRef> DepPackageRefs;
            std::vector<LocalRef> ArtifactRefs;
            std::optional<LocalRef> GlobalAllocatorModuleRef;
            bool HasGlobalAllocator = false;
            std::uint16_t GlobalAllocatorDepOrdinal = 0U;
            LocalRef GlobalAllocatorLocalDeclRef = LocalRef::null();
            std::string GlobalAllocatorModulePath;
            std::vector<std::uint8_t> GlobalAllocatorStableDeclKey;
            std::optional<LocalRef> GlobalAllocatorInstanceRef;
            std::optional<LocalRef> WellKnownItemsRef;
            std::vector<std::pair<std::string, std::vector<std::uint8_t>>> CoverageSharedKeys;
            std::vector<std::pair<std::vector<std::uint8_t>, std::uint32_t>> CoverageStartupHosts;
            std::vector<DependentPackageLite> Dependencies;
            std::vector<CompanionArtifactDesc> Artifacts;
    };

    // Lightweight manifest decoder requiring only ink::core, ink::target, and ink::codegen_options.
    // Validates RequiredFeatures == CurrentSemanticFeatures before decoding manifest payload.
    std::expected<PackageManifestLite, MetaError> readPackageManifestLite(const InkMetaContainerReader& Reader, std::string_view ArtifactPath = {}, std::optional<std::string_view> ExpectedPackageName = std::nullopt);
    std::expected<std::string, MetaError> readContainerUtf8String(const InkMetaContainerReader& Reader, LocalRef Ref, std::string_view ArtifactPath = {});
    // Validates framing and chunk sizes without allocating a contiguous copy of the blob.
    std::expected<FrozenByteView, MetaError> readContainerBlobView(const InkMetaContainerReader& Reader, LocalRef Ref, std::string_view ArtifactPath = {});
    std::expected<std::vector<std::uint8_t>, MetaError> readContainerBlobBytes(const InkMetaContainerReader& Reader, LocalRef Ref, std::string_view ArtifactPath = {});
} // namespace ink::inkmeta

#endif
