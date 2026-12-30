#ifndef INK_TOOLCHAIN_WORKSPACE_LOCKFILE_H
#define INK_TOOLCHAIN_WORKSPACE_LOCKFILE_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/module_names.h"
#include "ink/core/support/sha256.h"
#include "ink/core/support/version.h"
#include "ink/target/target_context.h"
#include "ink/toolchain/workspace/manifest.h"

#include <array>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ink::toolchain::workspace
{
    struct LockedVariant
    {
            std::string TargetKey;
            std::vector<std::pair<std::string, bool>> EffectiveFeatures;
            std::string ArtifactLocator;
            std::array<std::uint8_t, 32> ContentSha256{};
            std::array<std::uint8_t, 16> BuildUuid{};
            std::vector<std::pair<std::string, std::array<std::uint8_t, 16>>> RequiredDependencyBuilds;
            bool SelectedWithoutRequest = false;

            bool operator==(const LockedVariant&) const noexcept = default;
    };

    struct LockedPackageEntry
    {
            std::optional<TestScope> Scope;
            std::string Name;
            core::Version Version = core::Version(0, 1, 0);
            PackageOriginKind Origin = PackageOriginKind::LocalPath;
            std::string SourceLocator;
            std::optional<std::array<std::uint8_t, 32>> SourceSha256;
            std::vector<LockedVariant> Variants;
            std::vector<std::string> DirectDependencyNames;
            std::vector<std::string> DevDependencyNames;

            bool operator==(const LockedPackageEntry&) const noexcept = default;
    };

    struct LockfileDocument
    {
            static constexpr std::uint32_t CurrentFormatVersion = 1U;

            std::uint32_t FormatVersion = CurrentFormatVersion;
            std::vector<LockedPackageEntry> Packages;

            bool operator==(const LockfileDocument&) const noexcept = default;
    };

    struct LockfileBaseline
    {
            std::optional<LockfileDocument> Lockfile;
            std::unordered_map<std::string, std::array<std::uint8_t, 32>> ManifestRevisions;
    };

    enum class LockfileCommit : std::uint8_t
    {
        Committed,
        ResolveAgain,
    };

    class LockfileManager final
    {
        public:
            static std::expected<LockfileDocument, core::Diagnostic> readFile(std::string_view LockfilePath);
            static std::expected<LockfileDocument, core::Diagnostic> parseText(std::string_view Text, std::string_view LockfilePath = core::LockfileFileName);
            static void canonicalize(LockfileDocument& Document);
            static std::string serialize(const LockfileDocument& Document);

            static std::string formatTargetKey(const target::TargetContext& Target);
            static std::string formatTargetKey(target::TargetArch Arch, target::TargetOS OS, std::string_view AbiEnvironment, std::span<const std::string> AbiFlags, std::uint32_t PointerBits, std::uint32_t CIntBitWidth, bool SupportsCVariadic, std::uint64_t MaxAlignment, target::ByteOrder Order);
            static std::string formatRelativeLocator(std::string_view TargetPath, std::string_view BaseDir);
            static std::string formatGitLocator(std::string_view GitUrl, std::string_view GitRev);
            static std::expected<std::array<std::uint8_t, 32>, core::Diagnostic> computePathSourceSha256(std::string_view PackageRootDir, std::span<const std::string> RelativeInputFiles);
            static std::expected<std::array<std::uint8_t, 32>, core::Diagnostic> computeFileSha256(std::string_view FilePath);

            static std::expected<LockfileCommit, core::Diagnostic> commit(std::string_view LockfilePath, const LockfileBaseline& Base, const LockfileDocument& Proposed, std::span<const std::optional<TestScope>> ReadScopes, const std::unordered_map<std::string, std::string>& ManifestUpdates = {});
    };
} // namespace ink::toolchain::workspace

#endif
