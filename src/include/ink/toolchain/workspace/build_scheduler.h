#ifndef INK_TOOLCHAIN_WORKSPACE_BUILD_SCHEDULER_H
#define INK_TOOLCHAIN_WORKSPACE_BUILD_SCHEDULER_H

#include "ink/codegen/package_compiler.h"
#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/source/source_manager.h"
#include "ink/toolchain/driver/program_linker.h"
#include "ink/toolchain/workspace/artifact_cache.h"
#include "ink/toolchain/workspace/workspace_check.h"
#include "ink/toolchain/workspace/workspace_graph.h"

#include <cstdint>
#include <expected>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace ink::toolchain::workspace
{
    struct AttemptDiagnostics
    {
            std::shared_ptr<const core::SourceManager> Sources;
            std::vector<core::Diagnostic> Entries;
    };

    struct PackageBuildOutcome
    {
            std::uint32_t NodeIndex = 0;
            std::string PackageName;
            bool IsExecutableRoot = false;
            bool Succeeded = false;
            bool ReusedFromCache = false;
            std::shared_ptr<const CheckedPackage> Checked;
            std::shared_ptr<const codegen::PackageBuildResult> Build;
            std::string OutputInkMetaPath;
            std::string OutputCodeArtifactPath;
            std::optional<std::string> FinalLinkedArtifactPath;
            std::vector<std::string> LinkedArtifacts;
            std::uint64_t DurationMicros = 0;
    };

    struct BuildExecutionResult
    {
            bool Cancelled = false;
            std::vector<PackageBuildOutcome> Outcomes;

            const PackageBuildOutcome* findOutcome(std::uint32_t NodeIndex, bool IsExecutableRoot) const noexcept;
    };

    struct PreparedNodeCompileOptions
    {
            codegen::PackageBuildOptions Package;
            core::FrontendConfigLimits Frontend;
    };

    std::expected<PreparedNodeCompileOptions, core::Diagnostic> prepareNodePackageBuildOptions(const WorkspaceGraph& Graph, const PackageNode& Node, const BuildPlanOptions& Options, bool IsExecutableRoot, bool IsUnitTestBuild, const driver::ResolvedTargetSpec& Target, const std::optional<driver::ResolvedSysroot>& ActiveSysroot, std::function<std::string(const PackageNode&)> ResolveDepMetaPath);

    std::string formatBuildSummaryJson(std::string_view Command, const WorkspaceGraph& Graph, std::string_view TargetDir, const BuildExecutionResult& ExecResult, bool Succeeded);

    class ParallelBuildScheduler final
    {
        public:
            using LinkerInvokerFactory = std::function<std::unique_ptr<driver::NativeLinkerInvoker>()>;
            using PrePermitHook = std::function<void(std::uint32_t NodeIndex, bool IsExecutableRoot, bool IsCacheHit)>;
            using IntermediateSinkFactory = std::function<std::unique_ptr<codegen::PackageOutputSink>(std::uint32_t NodeIndex, bool IsExecutableRoot)>;
            using CompanionArchiveCallbackFactory = std::function<codegen::BuildCompanionArchiveFn(std::uint32_t NodeIndex, bool IsExecutableRoot)>;

            ParallelBuildScheduler(const WorkspaceGraph& Graph, ArtifactCacheStore& Cache, core::SourceManager& DeliverySources, core::DiagnosticEngine& Diagnostics);

            void setLinkerInvokerFactory(LinkerInvokerFactory Factory);
            void setPrePermitHook(PrePermitHook Hook);
            void setIntermediateSinkFactory(IntermediateSinkFactory Factory);
            void setCompanionArchiveCallbackFactory(CompanionArchiveCallbackFactory Factory);
            void setSkipFinalLink(bool Skip) noexcept;

            std::expected<BuildExecutionResult, core::Diagnostic> execute(const BuildPlanOptions& Options);

        private:
            void deliver(const AttemptDiagnostics& Batch);

            const WorkspaceGraph& Graph;
            ArtifactCacheStore& Cache;
            core::SourceManager& DeliverySources;
            core::DiagnosticEngine& Diagnostics;
            LinkerInvokerFactory CustomLinkerFactory;
            PrePermitHook OnPrePermit;
            IntermediateSinkFactory SinkFactory;
            CompanionArchiveCallbackFactory ArchiveFactory;
            bool SkipFinalLink = false;
    };
} // namespace ink::toolchain::workspace

#endif
