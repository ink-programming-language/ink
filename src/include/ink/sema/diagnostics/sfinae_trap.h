#ifndef INK_SEMA_DIAGNOSTICS_SFINAE_TRAP_H
#define INK_SEMA_DIAGNOSTICS_SFINAE_TRAP_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"

#include <cstdint>
#include <string>
#include <vector>

namespace ink::sema
{
    class SemaDiagEmitter;

    enum class SfinaePolicy : std::uint8_t
    {
        HardError,
        SfinaeEligible,
    };

    struct SuppressedCandidateFailure
    {
            core::DiagnosticKind Kind = core::DiagnosticKind::Unknown;
            core::SourceId Source;
            core::SourceRange Span;
            std::string Summary;
    };

    struct BufferedSfinaeWarning
    {
            core::Diagnostic Diag;
    };

    struct CandidateDiagnostics
    {
            std::vector<SuppressedCandidateFailure> Failures;
            std::vector<BufferedSfinaeWarning> Warnings;
    };

    enum class AttemptDisposition : std::uint8_t
    {
        Retain,
        Discard,
        Commit,
    };

    struct AttemptDiagnostics
    {
            std::vector<core::Diagnostic> Entries;
            std::uint64_t HardErrors = 0;
            std::uint64_t DeniedWarnings = 0;
    };

    class CandidateEffectScope final
    {
        public:
            CandidateEffectScope(SemaDiagEmitter& Emitter, CandidateDiagnostics& Result);
            ~CandidateEffectScope() noexcept;

            CandidateEffectScope(const CandidateEffectScope&) = delete;
            CandidateEffectScope& operator=(const CandidateEffectScope&) = delete;

        private:
            SemaDiagEmitter& Emitter;
            CandidateDiagnostics* ActiveCandidate = nullptr;
    };

    class CandidateSuspendGuard final
    {
        public:
            explicit CandidateSuspendGuard(SemaDiagEmitter& Emitter) noexcept;
            ~CandidateSuspendGuard() noexcept;

            CandidateSuspendGuard(const CandidateSuspendGuard&) = delete;
            CandidateSuspendGuard& operator=(const CandidateSuspendGuard&) = delete;

        private:
            SemaDiagEmitter& Emitter;
            std::vector<CandidateDiagnostics*> SavedCandidates;
    };

    class SfinaeDiagTrap final
    {
        public:
            explicit SfinaeDiagTrap(SemaDiagEmitter& Emitter) noexcept;
            ~SfinaeDiagTrap() noexcept;

            SfinaeDiagTrap(const SfinaeDiagTrap&) = delete;
            SfinaeDiagTrap& operator=(const SfinaeDiagTrap&) = delete;

            bool trappedSfinaeFailure() const noexcept;
            bool encounteredHardError() const noexcept;
            std::vector<SuppressedCandidateFailure> takeDiagnostics() noexcept;

        private:
            friend class SemaDiagEmitter;
            friend class SfinaeSuspendGuard;

            SemaDiagEmitter& Emitter;
            SfinaeDiagTrap* PreviousTrap = nullptr;
            bool HasHardError = false;
            std::vector<SuppressedCandidateFailure> Suppressed;
    };

    class SfinaeSuspendGuard final
    {
        public:
            explicit SfinaeSuspendGuard(SemaDiagEmitter& Emitter) noexcept;
            ~SfinaeSuspendGuard() noexcept;

            SfinaeSuspendGuard(const SfinaeSuspendGuard&) = delete;
            SfinaeSuspendGuard& operator=(const SfinaeSuspendGuard&) = delete;

        private:
            SemaDiagEmitter& Emitter;
            SfinaeDiagTrap* SavedTrap = nullptr;
            std::uint64_t HardErrorsBeforeSuspend = 0;
    };
} // namespace ink::sema

#endif
