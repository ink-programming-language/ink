#ifndef INK_CODEGEN_AOT_PROGRAM_INIT_SYNTHESIZER_H
#define INK_CODEGEN_AOT_PROGRAM_INIT_SYNTHESIZER_H

#include "ink/codegen/backend_emitter.h"
#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/sema/emission/init_hook_scheduler.h"

#include <expected>

namespace ink::codegen
{
    // Emits the standalone AOT startup object from a verified ProgramStartupPlan.
    class AotProgramInitSynthesizer final
    {
        public:
            explicit AotProgramInitSynthesizer(core::DiagnosticEngine* Diagnostics = nullptr) noexcept;

            std::expected<BackendEmitResult, core::Diagnostic> emitProgramInitObject(const sema::ProgramStartupPlan& Plan, const BackendOptions& Options, const BackendOutputPaths& Paths) const;

        private:
            core::DiagnosticEngine* Diagnostics = nullptr;
    };
} // namespace ink::codegen

#endif
