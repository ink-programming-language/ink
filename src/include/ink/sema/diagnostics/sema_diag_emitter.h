#ifndef INK_SEMA_DIAGNOSTICS_SEMA_DIAG_EMITTER_H
#define INK_SEMA_DIAGNOSTICS_SEMA_DIAG_EMITTER_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/diagnostics/sfinae_trap.h"

#include <cstdint>
#include <span>
#include <utility>

namespace ink::sema
{
    struct SemaSessionOptions;

    class SemaDiagEmitter final
    {
        public:
            SemaDiagEmitter(core::DiagnosticEngine& Engine, const LintRegistry& Lints, const LintScopeStack& ActiveLintScopes, const SemaSessionOptions& Options) noexcept;

            SemaDiagEmitter(const SemaDiagEmitter&) = delete;
            SemaDiagEmitter& operator=(const SemaDiagEmitter&) = delete;

            static SfinaePolicy sfinaePolicyOf(core::DiagnosticKind Kind) noexcept;

            template <core::DiagnosticKind Kind, typename... ArgumentTypes>
            bool emitError(core::SourceId Source, core::SourceRange Span, std::span<const core::DiagnosticRelatedInformation> Related, ArgumentTypes&&... Args)
            {
                auto Builder = core::makeDiagnosticBuilder<Kind>(Span, std::forward<ArgumentTypes>(Args)...).source(Source);
                for (const core::DiagnosticRelatedInformation& Note : Related)
                {
                    Builder.related(Note.Kind, Note.Source, Note.Span, Note.Arguments);
                }
                return emitErrorDiagnostic(std::move(Builder).build());
            }

            template <core::DiagnosticKind Kind, typename... ArgumentTypes>
            bool emitWarning(core::SourceId Source, core::SourceRange Span, std::span<const core::DiagnosticRelatedInformation> Related, ArgumentTypes&&... Args)
            {
                auto Builder = core::makeDiagnosticBuilder<Kind>(Span, std::forward<ArgumentTypes>(Args)...).source(Source);
                for (const core::DiagnosticRelatedInformation& Note : Related)
                {
                    Builder.related(Note.Kind, Note.Source, Note.Span, Note.Arguments);
                }
                return emitWarningDiagnostic(std::move(Builder).build());
            }

            bool emitErrorDiagnostic(core::Diagnostic Entry);
            bool emitWarningDiagnostic(core::Diagnostic Entry);

            void commitCandidateWarnings(CandidateDiagnostics& Result);
            AttemptDiagnostics* exchangeAttempt(AttemptDiagnostics* Sink) noexcept;
            void finishRequest(bool Cancelled);
            void finishAttempt(AttemptDiagnostics& Segment, AttemptDisposition Disposition);

            template <core::DiagnosticKind Kind, typename... ArgumentTypes>
            [[noreturn]] void emitIce(core::SourceId Source, core::SourceRange Span, ArgumentTypes&&... Args)
            {
                Engine.template reportICE<Kind>(Source, Span, std::forward<ArgumentTypes>(Args)...);
            }

            CandidateDiagnostics* currentCandidate() const noexcept;
            bool inSfinaeTrap() const noexcept;
            std::uint64_t hardErrorCount() const noexcept;
            std::uint64_t deniedWarningCount() const noexcept;

        private:
            friend class CandidateEffectScope;
            friend class SfinaeDiagTrap;
            friend class SfinaeSuspendGuard;

            bool deliverFormalWarning(core::Diagnostic Entry);
            void deliver(const core::Diagnostic& Entry);

            core::DiagnosticEngine& Engine;
            AttemptDiagnostics Request;
            AttemptDiagnostics* ActiveAttempt = nullptr;
            const LintRegistry& Lints;
            const LintScopeStack& ActiveLintScopes;
            const SemaSessionOptions& Options;
            CandidateDiagnostics* CurrentCandidate = nullptr;
            SfinaeDiagTrap* TopTrap = nullptr;
            std::uint64_t HardErrorCount = 0;
            std::uint64_t DeniedWarningCount = 0;
    };
} // namespace ink::sema

#endif
