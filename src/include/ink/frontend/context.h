#ifndef INK_FRONTEND_CONTEXT_H
#define INK_FRONTEND_CONTEXT_H

#include "ink/core/config/request_config.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/source/source_manager.h"

#include <utility>

namespace ink::frontend
{
    // Borrows services shared by frontend stages and carries immutable per-request frontend limits.
    class FrontendContext
    {
        public:
            explicit FrontendContext(core::SourceManager& Sources, core::DiagnosticEngine& Diagnostics)
                : Sources(Sources),
                  Diagnostics(Diagnostics),
                  Limits(core::defaultFrontendConfigLimits())
            {
            }

            explicit FrontendContext(core::SourceManager& Sources, core::DiagnosticEngine& Diagnostics, core::FrontendConfigLimits Limits)
                : Sources(Sources),
                  Diagnostics(Diagnostics),
                  Limits(Limits)
            {
            }

            auto& diagnosticEngine(this auto&& Self) noexcept
            {
                return std::forward_like<decltype(Self)&>(Self.Diagnostics);
            }

            auto& sourceManager(this auto&& Self) noexcept
            {
                return std::forward_like<decltype(Self)&>(Self.Sources);
            }

            const core::FrontendConfigLimits& limits() const noexcept
            {
                return Limits;
            }

        private:
            core::SourceManager& Sources;
            core::DiagnosticEngine& Diagnostics;
            core::FrontendConfigLimits Limits;
    };
} // namespace ink::frontend

#endif
