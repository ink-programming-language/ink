#ifndef INK_FRONTEND_CONTEXT_H
#define INK_FRONTEND_CONTEXT_H

#include "ink/core/config/request_config.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/source/source_manager.h"

#include <algorithm>
#include <utility>

namespace ink::frontend
{
    // Borrows services shared by frontend stages and carries immutable per-request frontend limits.
    class FrontendContext
    {
        public:
            explicit FrontendContext(core::SourceManager& Sources, core::DiagnosticEngine& Diagnostics, core::FrontendConfigLimits Limits = {})
                : Sources(Sources),
                  Diagnostics(Diagnostics),
                  Limits(clampLimits(Limits))
            {
            }

            FrontendContext(const FrontendContext&) = delete;
            FrontendContext& operator=(const FrontendContext&) = delete;
            FrontendContext(FrontendContext&&) = delete;
            FrontendContext& operator=(FrontendContext&&) = delete;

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
            static constexpr core::FrontendConfigLimits clampLimits(core::FrontendConfigLimits Limits) noexcept
            {
#define INK_CONFIG(Kind, EnvironmentName, DefaultValue)
#define INK_CONFIG_LIMIT(Group, Kind, EnvironmentName, Type, DefaultValue, Minimum) INK_CLAMP_##Group(Type, Kind, Minimum)
#define INK_CLAMP_Frontend(Type, Kind, Minimum) Limits.Kind = std::max<Type>(Limits.Kind, Type{Minimum});
#define INK_CLAMP_Sema(Type, Kind, Minimum)
#include "ink/core/config/config.def"
#undef INK_CLAMP_Frontend
#undef INK_CLAMP_Sema
#undef INK_CONFIG_LIMIT
#undef INK_CONFIG
                return Limits;
            }

            core::SourceManager& Sources;
            core::DiagnosticEngine& Diagnostics;
            core::FrontendConfigLimits Limits;
    };
} // namespace ink::frontend

#endif
