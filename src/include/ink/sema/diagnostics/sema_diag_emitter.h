#ifndef INK_SEMA_DIAGNOSTICS_SEMA_DIAG_EMITTER_H
#define INK_SEMA_DIAGNOSTICS_SEMA_DIAG_EMITTER_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/diagnostic/lint_overrides.h"
#include "ink/core/support/cancellation.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/diagnostics/sfinae_trap.h"

#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace ink::sema
{
    class SemaDiagEmitter final
    {
        public:
            SemaDiagEmitter(core::DiagnosticEngine& Engine, const LintRegistry& Lints, const LintScopeStack& ActiveLintScopes, std::span<const core::LintOverrideEntry> LintOverrides, core::CancellationToken Cancel = {});

            SemaDiagEmitter(const SemaDiagEmitter&) = delete;
            SemaDiagEmitter& operator=(const SemaDiagEmitter&) = delete;

            static SfinaePolicy sfinaePolicyOf(core::DiagnosticKind Kind) noexcept;

            template <core::DiagnosticKind Kind, typename... ArgumentTypes>
            void reportError(core::SourceId Source, core::SourceRange Span, ArgumentTypes&&... Args)
            {
                emitError<Kind>(Source, Span, {}, std::forward<ArgumentTypes>(Args)...);
            }

            template <core::DiagnosticKind Kind, typename... ArgumentTypes>
            void reportWarning(core::SourceId Source, core::SourceRange Span, ArgumentTypes&&... Args)
            {
                emitWarning<Kind>(Source, Span, {}, std::forward<ArgumentTypes>(Args)...);
            }

            template <core::DiagnosticKind Kind, typename... ArgumentTypes>
            bool emitError(core::SourceId Source, core::SourceRange Span, std::span<const core::DiagnosticRelatedInformation> Related, ArgumentTypes&&... Args)
            {
                static_assert(core::DiagnosticTraits<Kind>::DefaultSeverity == core::DiagnosticSeverity::Error, "emitError requires an Error-severity DiagnosticKind");
                return emitErrorDiagnostic(buildDiagnostic<Kind>(Source, Span, Related, std::forward<ArgumentTypes>(Args)...));
            }

            template <core::DiagnosticKind Kind, typename... ArgumentTypes>
            bool emitWarning(core::SourceId Source, core::SourceRange Span, std::span<const core::DiagnosticRelatedInformation> Related, ArgumentTypes&&... Args)
            {
                static_assert(core::DiagnosticTraits<Kind>::DefaultSeverity == core::DiagnosticSeverity::Warning, "emitWarning requires a Warning-severity DiagnosticKind");
                return emitWarningDiagnostic(buildDiagnostic<Kind>(Source, Span, Related, std::forward<ArgumentTypes>(Args)...));
            }

            bool emitErrorDiagnostic(core::Diagnostic Entry);
            bool emitWarningDiagnostic(core::Diagnostic Entry);

            template <typename ValueType>
            std::optional<ValueType> unwrapOrEmitError(std::expected<ValueType, core::Diagnostic> Result)
            {
                if (!Result.has_value())
                {
                    static_cast<void>(emitErrorDiagnostic(std::move(Result.error())));
                    return std::nullopt;
                }
                return std::move(*Result);
            }

            bool checkOrEmitError(std::expected<void, core::Diagnostic> Result)
            {
                if (!Result.has_value())
                {
                    static_cast<void>(emitErrorDiagnostic(std::move(Result.error())));
                    return false;
                }
                return true;
            }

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
            std::span<CandidateDiagnostics* const> candidateStack() const noexcept;
            bool inSfinaeTrap() const noexcept;
            std::uint64_t hardErrorCount() const noexcept;
            std::uint64_t deniedWarningCount() const noexcept;

        private:
            friend class CandidateEffectScope;
            friend class CandidateSuspendGuard;
            friend class SfinaeDiagTrap;
            friend class SfinaeSuspendGuard;

            template <core::DiagnosticKind Kind, typename... ArgumentTypes>
            static core::Diagnostic buildDiagnostic(core::SourceId Source, core::SourceRange Span, std::span<const core::DiagnosticRelatedInformation> Related, ArgumentTypes&&... Args)
            {
                auto Builder = core::makeDiagnosticBuilder<Kind>(Span, std::forward<ArgumentTypes>(Args)...).source(Source);
                for (const core::DiagnosticRelatedInformation& Note : Related)
                {
                    Builder.related(Note.Kind, Note.Source, Note.Span, Note.Arguments);
                }
                return std::move(Builder).build();
            }

            bool deliverFormalWarning(core::Diagnostic Entry);
            void deliver(core::Diagnostic Entry);

            core::DiagnosticEngine& Engine;
            AttemptDiagnostics Request;
            AttemptDiagnostics* ActiveAttempt = nullptr;
            const LintRegistry& Lints;
            const LintScopeStack& ActiveLintScopes;
            bool HasCancellationToken = false;
            std::uint64_t AllowOverrideMask = 0;
            std::uint64_t DenyOverrideMask = 0;
            std::vector<CandidateDiagnostics*> CandidateStack;
            SfinaeDiagTrap* TopTrap = nullptr;
            std::uint64_t HardErrorCount = 0;
            std::uint64_t DeniedWarningCount = 0;
    };

    // RAII guard for scoped AttemptDiagnostics buffering; discards buffered diagnostics on scope exit unless finished explicitly.
    class AttemptScopeGuard final
    {
        public:
            AttemptScopeGuard(SemaDiagEmitter& Emitter, AttemptDiagnostics& Segment) noexcept;
            ~AttemptScopeGuard() noexcept;

            AttemptScopeGuard(const AttemptScopeGuard&) = delete;
            AttemptScopeGuard& operator=(const AttemptScopeGuard&) = delete;

            void finish(AttemptDisposition Disposition);

        private:
            SemaDiagEmitter& Emitter;
            AttemptDiagnostics& Segment;
            AttemptDiagnostics* Previous = nullptr;
            bool Finished = false;
    };
} // namespace ink::sema

#endif
