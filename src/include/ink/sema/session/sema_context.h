#ifndef INK_SEMA_SESSION_SEMA_CONTEXT_H
#define INK_SEMA_SESSION_SEMA_CONTEXT_H

#include "ink/core/config/request_config.h"
#include "ink/frontend/context.h"

#include <memory>
#include <string_view>

namespace ink::sema
{
    class LintRegistry;

    class SemaContext final
    {
        public:
            SemaContext(frontend::FrontendContext& Frontend, const core::SemaConfigLimits& Limits);
            SemaContext(frontend::FrontendContext& Frontend, const core::SemaConfigLimits& Limits, std::shared_ptr<const LintRegistry> ValidatedLints);
            ~SemaContext();

            SemaContext(const SemaContext&) = delete;
            SemaContext& operator=(const SemaContext&) = delete;

            frontend::FrontendContext& frontend() noexcept;
            core::SourceManager& sourceManager() noexcept;
            const core::SourceManager& sourceManager() const noexcept;
            core::DiagnosticEngine& diagnostics() noexcept;
            const core::SemaConfigLimits& limits() const noexcept;
            const LintRegistry& lintRegistry() const noexcept;
            bool isKnownLintRule(std::string_view Name) const noexcept;

        private:
            frontend::FrontendContext& Frontend;
            core::SemaConfigLimits Limits;
            std::shared_ptr<const LintRegistry> Lints;
    };
} // namespace ink::sema

#endif
