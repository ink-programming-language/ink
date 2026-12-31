#include "ink/sema/session/sema_context.h"

#include "ink/sema/diagnostics/lint_registry.h"

#include <utility>

namespace ink::sema
{
    SemaContext::SemaContext(frontend::FrontendContext& Frontend, const core::SemaConfigLimits& Limits)
        : Frontend(Frontend),
          Limits(Limits),
          Lints(LintRegistry::defaultInstance())
    {
    }

    SemaContext::SemaContext(frontend::FrontendContext& Frontend, const core::SemaConfigLimits& Limits, std::shared_ptr<const LintRegistry> ValidatedLints)
        : Frontend(Frontend),
          Limits(Limits),
          Lints(ValidatedLints != nullptr ? std::move(ValidatedLints) : LintRegistry::defaultInstance())
    {
    }

    SemaContext::~SemaContext() = default;

    frontend::FrontendContext& SemaContext::frontend() noexcept
    {
        return Frontend;
    }

    core::SourceManager& SemaContext::sourceManager() noexcept
    {
        return Frontend.sourceManager();
    }

    const core::SourceManager& SemaContext::sourceManager() const noexcept
    {
        return Frontend.sourceManager();
    }

    core::DiagnosticEngine& SemaContext::diagnostics() noexcept
    {
        return Frontend.diagnosticEngine();
    }

    const core::SemaConfigLimits& SemaContext::limits() const noexcept
    {
        return Limits;
    }

    const LintRegistry& SemaContext::lintRegistry() const noexcept
    {
        return *Lints;
    }

    bool SemaContext::isKnownLintRule(std::string_view Name) const noexcept
    {
        return Lints->isExtension(Name) || Lints->resolveLintMask(Name).has_value();
    }
} // namespace ink::sema
