#include "ink/sema/session/sema_context.h"

#include "ink/sema/diagnostics/lint_registry.h"

#include <utility>

namespace ink::sema
{
    SemaContext::SemaContext(frontend::FrontendContext& Frontend, const core::SemaConfigLimits& Limits)
        : Frontend(Frontend),
          Limits(std::make_unique<core::SemaConfigLimits>(Limits)),
          Lints(std::make_shared<const LintRegistry>())
    {
    }

    SemaContext::SemaContext(frontend::FrontendContext& Frontend, const core::SemaConfigLimits& Limits, std::shared_ptr<const LintRegistry> ValidatedLints)
        : Frontend(Frontend),
          Limits(std::make_unique<core::SemaConfigLimits>(Limits)),
          Lints(ValidatedLints != nullptr ? std::move(ValidatedLints) : std::make_shared<const LintRegistry>())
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

    core::DiagnosticEngine& SemaContext::diagnostics() noexcept
    {
        return Frontend.diagnosticEngine();
    }

    const core::SemaConfigLimits& SemaContext::limits() const noexcept
    {
        return *Limits;
    }

    const LintRegistry& SemaContext::lintRegistry() const noexcept
    {
        return *Lints;
    }
} // namespace ink::sema
