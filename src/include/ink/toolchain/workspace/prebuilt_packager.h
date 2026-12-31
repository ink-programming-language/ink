#ifndef INK_TOOLCHAIN_WORKSPACE_PREBUILT_PACKAGER_H
#define INK_TOOLCHAIN_WORKSPACE_PREBUILT_PACKAGER_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/source/source_manager.h"
#include "ink/toolchain/workspace/workspace_graph.h"

#include <array>
#include <expected>
#include <optional>
#include <string>
#include <vector>

namespace ink::toolchain::workspace
{
    struct PrebuiltPublishOptions
    {
            BuildPlanOptions BuildOptions;
            std::optional<std::string> PrebuiltTargetTriple;
            std::string OutputDir;
            std::optional<std::string> RemoteRegistryUrl;
            const RegistryTransport* RemoteRegistry = nullptr;
            bool DryRun = false;
            bool MarkAsDefaultVariant = true;
            bool SourceOnly = false;
    };

    struct PublishedPackageArtifact
    {
            std::string PackageName;
            std::string Version;
            std::string InkMetaPath;
            std::string CompanionArchivePath;
            std::string SourceArchivePath;
            std::string ManifestJsonPath;
            std::string IndexJsonPath;
            std::array<std::uint8_t, 16> BuildUuid{};
            std::array<std::uint8_t, 32> MetaSha256{};
            std::array<std::uint8_t, 32> ArchiveSha256{};
            std::array<std::uint8_t, 32> SourceArchiveSha256{};
    };

    struct PrebuiltPublishResult
    {
            bool DryRun = false;
            std::vector<PublishedPackageArtifact> Artifacts;
    };

    class PrebuiltPackager final
    {
        public:
            static std::expected<PrebuiltPublishResult, core::Diagnostic> publish(const WorkspaceGraph& Graph, const PrebuiltPublishOptions& Options, core::SourceManager& Sources, core::DiagnosticEngine& Diagnostics);
            static std::expected<PrebuiltPublishResult, core::Diagnostic> publish(const WorkspaceGraph& Graph, const PrebuiltPublishOptions& Options, core::DiagnosticEngine& Diagnostics);
    };
} // namespace ink::toolchain::workspace

#endif
