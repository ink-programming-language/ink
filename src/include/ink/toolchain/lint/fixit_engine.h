#ifndef INK_TOOLCHAIN_LINT_FIXIT_ENGINE_H
#define INK_TOOLCHAIN_LINT_FIXIT_ENGINE_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/sema/check/overload_resolver.h"
#include "ink/toolchain/lint/lint_pass.h"

#include <cstddef>
#include <expected>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ink::toolchain::lint
{
    struct MigrationInputs
    {
            std::string PackageName;
            std::string SourceDigest;
            std::string DependencyDigest;
            std::string ConfigDigest;
    };

    class MemberMigration final
    {
        public:
            using RecheckFn = std::function<std::expected<bool, core::Diagnostic>(const FixSuggestion& Trial, sema::MemberBindingObserver& Observer)>;
            static std::expected<std::vector<LintFinding>, core::Diagnostic> plan(std::string_view SnapshotJson, const MigrationInputs& Inputs, const RecheckFn& Recheck);
    };

    struct FixBatch
    {
            MigrationInputs Inputs;
            std::unordered_map<std::string, std::string> FileDigests;
            std::vector<FixSuggestion> Suggestions;
            std::function<std::expected<bool, core::Diagnostic>(const MigrationInputs&, const std::unordered_map<std::string, std::string>&)> ValidateInputs;
            std::function<std::expected<bool, core::Diagnostic>()> Recheck;
            // Optional fault-injection hook for testing two-phase rollback behavior.
            std::function<bool(std::string_view TargetPath, std::size_t FileOrdinal)> InjectReplaceFailure;
    };

    class FixItEngine final
    {
        public:
            static std::expected<std::size_t, core::Diagnostic> applyFixes(const FixBatch& Batch, bool DryRun, bool AllowDirtyWorkspace);
            static std::expected<std::string, core::Diagnostic> computeFileDigestHex(std::string_view CanonicalPath);
    };
} // namespace ink::toolchain::lint

#endif
