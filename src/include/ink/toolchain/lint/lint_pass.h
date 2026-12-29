#ifndef INK_TOOLCHAIN_LINT_LINT_PASS_H
#define INK_TOOLCHAIN_LINT_LINT_PASS_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/source/text_edit.h"
#include "ink/hir/hir_module.h"
#include "ink/sema/session/sema_session.h"

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace ink::toolchain::lint
{
    enum class LintCategory : std::uint8_t
    {
        Correctness,
        OwnershipAndPerf,
        FfiBoundary,
        StyleAndComplexity,
    };

    enum class LintLevel : std::uint8_t
    {
        Allow,
        Warn,
        Deny,
    };

    struct LintRuleMetadata
    {
            std::string_view RuleName;
            LintCategory Category = LintCategory::Correctness;
            LintLevel DefaultLevel = LintLevel::Warn;
            std::string_view Summary;
    };

    struct FixSuggestion
    {
            std::string Message;
            bool MachineApplicable = false;
            std::unordered_map<std::string, std::vector<core::TextEdit>> FileEdits;
    };

    struct LintFinding
    {
            std::string RuleName;
            core::Diagnostic Diag;
            std::vector<FixSuggestion> Fixes;
    };

    struct PendingLintFinding
    {
            sema::ExtensionLintSite Site;
            std::string RuleName;
            core::Diagnostic Diag;
            std::vector<FixSuggestion> Fixes;
    };

    class LintPass
    {
        public:
            virtual ~LintPass() = default;
            virtual std::span<const LintRuleMetadata> declaredRules() const noexcept = 0;
            virtual void analyze(const sema::SemaSession& Session, const hir::HirModule& Module, std::vector<PendingLintFinding>& OutFindings) = 0;
    };

    class LintPassManager final
    {
        public:
            void registerPass(std::unique_ptr<LintPass> Pass);
            void setRuleLevel(std::string_view RuleName, LintLevel Level);
            bool applyProfile(std::string_view ProfileName);
            std::vector<LintRuleMetadata> allRuleMetadata() const;
            std::vector<std::string> allRuleNames() const;
            std::vector<LintFinding> runOnPackage(const sema::SemaSession& Session, std::span<const std::unique_ptr<hir::HirModule>> Modules) const;
            std::vector<LintFinding> runOnModules(const sema::SemaSession& Session, std::span<const hir::HirModule* const> Modules) const;

        private:
            std::vector<std::unique_ptr<LintPass>> Passes;
            std::unordered_map<std::string, LintLevel> LevelOverrides;
    };

    void registerBuiltinLintPasses(LintPassManager& Manager);
    std::vector<std::pair<std::string, std::string>> builtinExtensionLintRegistrations();
} // namespace ink::toolchain::lint

#endif
