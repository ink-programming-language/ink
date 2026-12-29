#ifndef INK_TOOLCHAIN_WORKSPACE_ARTIFACT_CACHE_H
#define INK_TOOLCHAIN_WORKSPACE_ARTIFACT_CACHE_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/toolchain/workspace/workspace_graph.h"

#include <cstddef>
#include <expected>
#include <optional>
#include <string>
#include <string_view>

namespace ink::toolchain::workspace
{
    class ArtifactCacheStore final
    {
        public:
            explicit ArtifactCacheStore(std::string CacheRootDir);

            std::string_view cacheRootDir() const noexcept
            {
                return CacheRootDir;
            }

            std::string packageDir(const PackageNode& Node, std::string_view CanonicalTriple, std::string_view Profile, bool IsExecutableRoot = false) const;
            std::string packageInkMetaPath(const PackageNode& Node, std::string_view CanonicalTriple, std::string_view Profile, bool IsExecutableRoot = false) const;
            std::string packageObjectPath(const PackageNode& Node, std::string_view CanonicalTriple, std::string_view Profile, std::string_view ObjectExtension = ".obj", bool IsExecutableRoot = false) const;
            std::string finalArtifactPath(const PackageNode& Node, std::string_view CanonicalTriple, std::string_view Profile, const driver::ResolvedTargetSpec& Target) const;
            std::string finalArtifactPath(const PackageNode& Node, std::string_view CanonicalTriple, std::string_view Profile) const;

            std::expected<void, core::Diagnostic> clean(std::optional<std::string_view> OnlyPackage = std::nullopt, std::optional<std::string_view> OnlyTriple = std::nullopt);
            std::expected<std::size_t, core::Diagnostic> gcUnreferencedGenerations();

        private:
            std::string CacheRootDir;
    };
} // namespace ink::toolchain::workspace

#endif
