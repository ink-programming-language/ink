#ifndef INK_TOOLCHAIN_WORKSPACE_REGISTRY_SCHEMA_H
#define INK_TOOLCHAIN_WORKSPACE_REGISTRY_SCHEMA_H

#include <string>
#include <string_view>

namespace ink::toolchain::workspace::registry_schema
{
    inline constexpr std::string_view ApiVersionPrefix = "/v1";
    inline constexpr std::string_view IndexFileName = "index.json";
    inline constexpr std::string_view ManifestFileName = "manifest.json";

    inline constexpr std::string_view KeyPackage = "package";
    inline constexpr std::string_view KeyVersion = "version";
    inline constexpr std::string_view KeyVersions = "versions";
    inline constexpr std::string_view KeyManifest = "manifest";
    inline constexpr std::string_view KeyInkVersion = "ink_version";
    inline constexpr std::string_view KeyFeatures = "features";
    inline constexpr std::string_view KeyDependencies = "dependencies";
    inline constexpr std::string_view KeyName = "name";
    inline constexpr std::string_view KeySysroot = "sysroot";
    inline constexpr std::string_view KeyIndex = "index";
    inline constexpr std::string_view KeyMeta = "meta";
    inline constexpr std::string_view KeyPath = "path";
    inline constexpr std::string_view KeyDefaultFeatures = "default_features";
    inline constexpr std::string_view KeySource = "source";
    inline constexpr std::string_view KeyLocalDir = "local_dir";
    inline constexpr std::string_view KeyArchive = "archive";
    inline constexpr std::string_view KeySha256 = "sha256";
    inline constexpr std::string_view KeyVariants = "variants";
    inline constexpr std::string_view KeyTargetKey = "target_key";
    inline constexpr std::string_view KeyIsDefault = "is_default";
    inline constexpr std::string_view KeyArtifact = "artifact";
    inline constexpr std::string_view KeyCompanions = "companions";
    inline constexpr std::string_view KeyArtifactSha256 = "artifact_sha256";
    inline constexpr std::string_view KeyBuildUuid = "build_uuid";
    inline constexpr std::string_view KeyEffectiveFeatures = "effective_features";
    inline constexpr std::string_view KeyRequiredDependencyBuilds = "required_dependency_builds";

    inline std::string trimTrailingSlashes(std::string_view Url)
    {
        while (!Url.empty() && Url.back() == '/')
        {
            Url.remove_suffix(1U);
        }
        return std::string(Url);
    }

    inline std::string packageIndexPath(std::string_view PackageName)
    {
        return std::string(ApiVersionPrefix) + "/packages/" + std::string(PackageName) + "/" + std::string(IndexFileName);
    }

    inline std::string packageIndexUrl(std::string_view BaseUrl, std::string_view PackageName)
    {
        return trimTrailingSlashes(BaseUrl) + packageIndexPath(PackageName);
    }

    inline std::string packageManifestUrl(std::string_view BaseUrl, std::string_view PackageName, std::string_view Version)
    {
        return trimTrailingSlashes(BaseUrl) + std::string(ApiVersionPrefix) + "/packages/" + std::string(PackageName) + "/" + std::string(Version) + "/" + std::string(ManifestFileName);
    }

    inline std::string artifactUrl(std::string_view BaseUrl, std::string_view Sha256Hex)
    {
        return trimTrailingSlashes(BaseUrl) + std::string(ApiVersionPrefix) + "/artifacts/" + std::string(Sha256Hex);
    }
} // namespace ink::toolchain::workspace::registry_schema

#endif
