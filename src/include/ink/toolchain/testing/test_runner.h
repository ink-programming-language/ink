#ifndef INK_TOOLCHAIN_TESTING_TEST_RUNNER_H
#define INK_TOOLCHAIN_TESTING_TEST_RUNNER_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/diagnostic/structured_diagnostic_formatter.h"
#include "ink/sema/session/sema_ids.h"
#include "ink/sema/session/sema_session.h"
#include "ink/toolchain/docgen/doc_builder.h"
#include "ink/toolchain/testing/test_descriptor.h"
#include "ink/toolchain/testing/test_reporter.h"
#include "ink/toolchain/workspace/artifact_cache.h"
#include "ink/toolchain/workspace/workspace_graph.h"

#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace ink::toolchain::testing
{
    struct TestRunRequest
    {
            workspace::BuildPlanOptions BuildOptions;
            std::optional<std::vector<UiCaseInput>> UiCases;
            std::vector<std::string> Filters;
            std::vector<std::string> HarnessArgs;
            bool ExactFilter = false;
            bool RunUnit = true;
            bool RunIntegration = true;
            bool RunDocTests = true;
            bool RunCompileFailUi = false;
            bool CompileOnly = false;
            bool ListOnly = false;
            bool NoCapture = false;
            bool FailFast = false;
            bool IncludeIgnored = false;
            bool OnlyIgnored = false;
            std::uint32_t TestThreads = 0;
            std::uint64_t TimeoutMillis = 60'000;
            std::optional<std::string> ExternalRunnerPrefix;
            std::optional<std::string> ReportOutputPath;
            std::optional<std::string> StdoutCapturePath;
            std::optional<std::string> StderrCapturePath;
            TestReportFormat ReportFormat = TestReportFormat::Pretty;
            core::DiagnosticOutputStyle ErrorStyle = core::DiagnosticOutputStyle::Human;
    };

    class TestDiscoveryHook
    {
        public:
            virtual ~TestDiscoveryHook() = default;
            virtual std::vector<TestCaseDescriptor> discoverUnitTests(const sema::SemaSession& Session, std::span<const sema::ModuleId> Modules) const;
    };

    struct DocTestSnippet
    {
            std::string CanonicalTestName;
            std::string OwnerPackageName;
            std::string Mode; // "program" or "statements"
            std::string PrefixSource;
            std::string BodySource;
            std::string SynthesizedSource;
            std::string SourcePath;
            std::vector<core::SourceRange> OriginalLines;
            // Maps each 0-based physical line in SynthesizedSource back to its original doc comment byte span (nullopt for synthesized wrapper lines).
            std::vector<std::optional<core::SourceRange>> SynthesizedLineToOriginal;
    };

    // Extract executable doc test snippets (`ink program` / `ink statements` with optional standalone `// ink-body` divider) from a DocPackageModel.
    std::expected<std::vector<DocTestSnippet>, core::Diagnostic> extractDocTestSnippets(const docgen::DocPackageModel& Model, const core::SourceManager* Sources = nullptr);

    // Build UiCaseInput list from a resolved WorkspaceGraph's CompileFailUi test graphs (used by ink-test CLI and tests).
    std::expected<std::vector<UiCaseInput>, core::Diagnostic> buildUiCaseInputsFromGraph(const workspace::WorkspaceGraph& Graph, const workspace::ArtifactCacheStore& Cache, const workspace::BuildPlanOptions& Options);

    // Validate output channel exclusivity before compiling or running tests (arch-toolchain-cli-common / test output & capture).
    std::expected<void, core::Diagnostic> precheckTestChannels(const TestRunRequest& Request, const std::optional<std::string>& LogFilePath = std::nullopt);

    class TestRunner final
    {
        public:
            TestRunner(const workspace::WorkspaceGraph& Graph, workspace::ArtifactCacheStore& Cache, core::DiagnosticEngine& Diagnostics, const TestDiscoveryHook& Discovery, const docgen::DocCommentExtractor* Extractor = nullptr, core::SourceManager* DiagnosticSources = nullptr);

            std::expected<TestRunResult, core::Diagnostic> execute(const TestRunRequest& Request);

        private:
            const workspace::WorkspaceGraph& Graph;
            workspace::ArtifactCacheStore& Cache;
            core::DiagnosticEngine& Diagnostics;
            const TestDiscoveryHook& Discovery;
            const docgen::DocCommentExtractor* Extractor = nullptr;
            core::SourceManager* DiagnosticSources = nullptr;
    };
} // namespace ink::toolchain::testing

#endif
