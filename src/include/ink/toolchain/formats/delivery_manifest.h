#ifndef INK_TOOLCHAIN_FORMATS_DELIVERY_MANIFEST_H
#define INK_TOOLCHAIN_FORMATS_DELIVERY_MANIFEST_H

#include <expected>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ink::toolchain::formats
{
    struct DeliveryManifestFile
    {
            std::string Path;
            std::string Sha256;
    };

    struct DeliveryManifestSupportLib
    {
            std::string Kind;
            std::string Path;
            std::string Sha256;
    };

    struct DeliveryManifestPackage
    {
            std::string Name;
            std::string Version;
            std::string BuildUuid;
            std::string MetaPath;
            std::string MetaSha256;
            std::vector<std::string> DirectDependencies;
            std::vector<DeliveryManifestFile> Companions;
    };

    struct DeliveryManifest
    {
            int SchemaVersion = 1;
            std::string Target;
            bool Complete = false;
            std::optional<DeliveryManifestFile> Runtime;
            std::vector<DeliveryManifestSupportLib> SupportLibraries;
            std::vector<DeliveryManifestPackage> Packages;
    };

    // Resolves a relative manifest path inside BaseDir, rejecting absolute paths, drive prefixes, and `.`/`..` traversal.
    std::optional<std::filesystem::path> resolveSafeRelativeManifestPath(const std::filesystem::path& BaseDir, std::string_view RelUtf8);

    // Parses and structurally validates a delivery_manifest.json document (schemaVersion == 1, optional target check).
    std::expected<DeliveryManifest, std::string> parseDeliveryManifest(std::string_view JsonText, std::string_view ExpectedTargetTriple = {});

    // Serializes a DeliveryManifest to pretty-printed JSON with a trailing newline.
    std::string serializeDeliveryManifest(const DeliveryManifest& Manifest);
} // namespace ink::toolchain::formats

#endif
