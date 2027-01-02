#ifndef INK_TOOLCHAIN_IDE_INTERNAL_H
#define INK_TOOLCHAIN_IDE_INTERNAL_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/source/source_id.h"
#include "ink/core/source/source_manager.h"
#include "ink/core/source/source_range.h"
#include "ink/frontend/context.h"
#include "ink/frontend/parser/parser.h"
#include "ink/frontend/preprocessor/preprocessor.h"
#include "ink/frontend/tokenizer/tokenizer.h"
#include "ink/sema/check/overload_resolver.h"
#include "ink/toolchain/docgen/doc_builder.h"
#include "ink/toolchain/ide/analysis_host.h"
#include "ink/toolchain/ide/analysis_snapshot.h"
#include "ink/toolchain/workspace/workspace_check.h"
#include "ink/toolchain/workspace/workspace_graph.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace ink::toolchain::ide
{
    struct FilePreprocInfo
    {
            std::string CanonicalPath;
            std::string PackageName;
            DocumentSnapshot Doc;
            std::vector<core::SourceRange> InactiveRanges;
            std::vector<core::SourceRange> LineComments;
            std::vector<frontend::tokenizer::TriviaToken> Trivia;
            std::vector<frontend::tokenizer::Token> RawTokens;
            std::shared_ptr<core::SourceManager> LocalSources;
            core::SourceId LocalSourceId;
    };

    struct AnalyzedPackageEntry
    {
            std::uint32_t NodeIndex = 0;
            std::string PackageName;
            std::string PackageRootDir;
            target::TargetContext OwnedTarget = target::TargetContext::native();
            workspace::PackageCheckRequest CheckRequest;
            workspace::PackageCheckOutcome Outcome;
            std::vector<sema::MemberLookup> MemberLookups;
            std::vector<ResourceObservation> ResourceObservations;
            std::vector<std::string> OwnedCanonicalPaths;
    };

    struct AnalysisSnapshot::SnapshotData
    {
            std::uint64_t Generation = 0;
            std::uint64_t CapturedVfsRevision = 0;
            bool IsWorkspaceMode = false;
            bool AllowComptimeIoInIde = false;
            std::optional<workspace::WorkspaceGraph> WorkspaceGraphCopy;
            workspace::BuildPlanOptions EnvOptions;
            std::optional<TestAnalysisTarget> TestTarget;
            ExtraCodeActionProvider CodeActionExt;

            // CanonicalPath -> DocumentSnapshot (all files tracked in this snapshot)
            std::unordered_map<std::string, DocumentSnapshot> Documents;
            // CanonicalPath -> lexical/preprocessor info (tokens, comments, inactive ranges)
            std::unordered_map<std::string, FilePreprocInfo> FileInfo;
            // PackageName -> AnalyzedPackageEntry
            std::unordered_map<std::string, AnalyzedPackageEntry> PackagesByName;
            std::vector<std::string> PackageOrder;
            // CanonicalPath -> owning PackageName
            std::unordered_map<std::string, std::string> PathToPackage;
            // CanonicalPath -> Diagnostics scoped to that file (ordered deterministically)
            std::unordered_map<std::string, std::vector<core::Diagnostic>> DiagnosticsByPath;
            // CanonicalPath -> SourceManager that owns the SourceIds referenced in DiagnosticsByPath
            std::unordered_map<std::string, std::shared_ptr<const core::SourceManager>> DiagSourcesByPath;
    };
} // namespace ink::toolchain::ide

#endif
