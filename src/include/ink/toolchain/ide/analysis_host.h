#ifndef INK_TOOLCHAIN_IDE_ANALYSIS_HOST_H
#define INK_TOOLCHAIN_IDE_ANALYSIS_HOST_H

#include "ink/toolchain/ide/analysis_snapshot.h"
#include "ink/toolchain/ide/ide_types.h"
#include "ink/toolchain/ide/vfs.h"
#include "ink/toolchain/workspace/workspace_check.h"
#include "ink/toolchain/workspace/workspace_graph.h"

#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace ink::toolchain::ide
{
    // Extension hook allowing ink::lint (Stage 8.1) to contribute lint diagnostics and MachineApplicable/Suggested FixIt code actions to IDE snapshots.
    using ExtraCodeActionProvider = std::function<std::vector<CodeAction>(const workspace::CheckedPackage& Package, std::string_view CanonicalPath, core::SourceRange Range, const DocumentSnapshot& Doc, std::span<const core::Diagnostic> BaseDiagnostics)>;

    class AnalysisHost final
    {
        public:
            explicit AnalysisHost(VirtualFileSystem& Vfs);
            ~AnalysisHost();

            AnalysisHost(const AnalysisHost&) = delete;
            AnalysisHost& operator=(const AnalysisHost&) = delete;

            void configureWorkspace(workspace::WorkspaceGraph Graph, workspace::BuildPlanOptions EnvOptions, bool AllowComptimeIoInIde, std::optional<TestAnalysisTarget> TestTarget = std::nullopt);
            void configureStandalone(std::string CanonicalPath, workspace::BuildPlanOptions EnvOptions, bool AllowComptimeIoInIde);
            void openStandaloneFile(std::string CanonicalPath, workspace::BuildPlanOptions EnvOptions, bool AllowComptimeIoInIde);
            void closeStandaloneFile(std::string_view CanonicalPath);
            void setExtraCodeActionProvider(ExtraCodeActionProvider Provider);
            void setValidatedLints(std::shared_ptr<const sema::LintRegistry> Lints);
            void applyFileChanges(std::span<const std::string> ChangedCanonicalPaths);
            void cancelInFlightQueries() noexcept;
            AnalysisSnapshot snapshot() const;
            bool isCurrent(const AnalysisSnapshot& Snapshot) const;

        private:
            VirtualFileSystem& Vfs;
            struct HostState;
            std::unique_ptr<HostState> State;
    };
} // namespace ink::toolchain::ide

#endif
