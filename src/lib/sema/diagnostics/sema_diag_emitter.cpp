#include "ink/sema/diagnostics/sema_diag_emitter.h"

#include "ink/core/diagnostic/diagnostic_formatter.h"
#include "ink/sema/session/sema_session.h"

#include <utility>

namespace ink::sema
{
    CandidateEffectScope::CandidateEffectScope(SemaDiagEmitter& Emitter, CandidateDiagnostics& Result) noexcept
        : Emitter(Emitter),
          PreviousCandidate(Emitter.CurrentCandidate)
    {
        Emitter.CurrentCandidate = &Result;
    }

    CandidateEffectScope::~CandidateEffectScope() noexcept
    {
        Emitter.CurrentCandidate = PreviousCandidate;
    }

    SfinaeDiagTrap::SfinaeDiagTrap(SemaDiagEmitter& Emitter) noexcept
        : Emitter(Emitter),
          PreviousTrap(Emitter.TopTrap)
    {
        Emitter.TopTrap = this;
    }

    SfinaeDiagTrap::~SfinaeDiagTrap() noexcept
    {
        Emitter.TopTrap = PreviousTrap;
        if (HasHardError && PreviousTrap != nullptr)
        {
            PreviousTrap->HasHardError = true;
        }
    }

    bool SfinaeDiagTrap::trappedSfinaeFailure() const noexcept
    {
        return !Suppressed.empty();
    }

    bool SfinaeDiagTrap::encounteredHardError() const noexcept
    {
        return HasHardError;
    }

    std::vector<SuppressedCandidateFailure> SfinaeDiagTrap::takeDiagnostics() noexcept
    {
        return std::move(Suppressed);
    }

    SfinaeSuspendGuard::SfinaeSuspendGuard(SemaDiagEmitter& Emitter) noexcept
        : Emitter(Emitter),
          SavedTrap(Emitter.TopTrap),
          HardErrorsBeforeSuspend(Emitter.HardErrorCount)
    {
        Emitter.TopTrap = nullptr;
    }

    SfinaeSuspendGuard::~SfinaeSuspendGuard() noexcept
    {
        Emitter.TopTrap = SavedTrap;
        if (SavedTrap != nullptr && Emitter.HardErrorCount > HardErrorsBeforeSuspend)
        {
            SavedTrap->HasHardError = true;
        }
    }

    SemaDiagEmitter::SemaDiagEmitter(core::DiagnosticEngine& Engine, const LintRegistry& Lints, const LintScopeStack& ActiveLintScopes, const SemaSessionOptions& Options) noexcept
        : Engine(Engine),
          Lints(Lints),
          ActiveLintScopes(ActiveLintScopes),
          Options(Options)
    {
        if (Options.Cancel.valid())
        {
            exchangeAttempt(&Request);
        }
    }

    void SemaDiagEmitter::finishRequest(bool Cancelled)
    {
        if (!Options.Cancel.valid())
        {
            return;
        }
        exchangeAttempt(nullptr);
        finishAttempt(Request, Cancelled ? AttemptDisposition::Discard : AttemptDisposition::Commit);
        exchangeAttempt(&Request);
    }

    SfinaePolicy SemaDiagEmitter::sfinaePolicyOf(core::DiagnosticKind Kind) noexcept
    {
        switch (Kind)
        {
#define INK_SEMA_SUBSTITUTION_FAILURE(Kind) case core::DiagnosticKind::Kind:
#include "ink/sema/diagnostics/diagnostic_policy.def"
#undef INK_SEMA_SUBSTITUTION_FAILURE
            return SfinaePolicy::SfinaeEligible;
        default:
            return SfinaePolicy::HardError;
        }
    }

    bool SemaDiagEmitter::emitErrorDiagnostic(core::Diagnostic Entry)
    {
        if (TopTrap != nullptr && sfinaePolicyOf(Entry.Kind) == SfinaePolicy::SfinaeEligible)
        {
            TopTrap->Suppressed.push_back(SuppressedCandidateFailure{Entry.Kind, Entry.Source, Entry.Span, core::formatDiagnosticMessage(Entry).Message});
            return false;
        }
        ++HardErrorCount;
        if (TopTrap != nullptr)
        {
            for (SfinaeDiagTrap* Frame = TopTrap; Frame != nullptr; Frame = Frame->PreviousTrap)
            {
                Frame->HasHardError = true;
            }
        }
        deliver(Entry);
        return true;
    }

    bool SemaDiagEmitter::emitWarningDiagnostic(core::Diagnostic Entry)
    {
        const std::optional<std::uint16_t> Bit = Lints.bitForDiagnostic(Entry.Kind);
        if (Bit.has_value() && ActiveLintScopes.isAllowed(*Bit))
        {
            return false;
        }
        if (Entry.Kind == core::DiagnosticKind::SemaUserCompileWarning || CurrentCandidate == nullptr)
        {
            return deliverFormalWarning(std::move(Entry));
        }
        CurrentCandidate->Warnings.push_back(BufferedSfinaeWarning{std::move(Entry)});
        return true;
    }

    bool SemaDiagEmitter::deliverFormalWarning(core::Diagnostic Entry)
    {
        const std::optional<std::uint16_t> Bit = Lints.bitForDiagnostic(Entry.Kind);
        std::optional<LintOverrideLevel> MatchedLevel;
        if (Bit.has_value())
        {
            const std::uint64_t BitMask = std::uint64_t{1U} << *Bit;
            for (const LintOverrideEntry& Override : Options.LintOverrides)
            {
                const std::optional<std::uint64_t> OverrideMask = Lints.resolveLintMask(Override.LintName);
                if (OverrideMask.has_value() && (*OverrideMask & BitMask) != 0U)
                {
                    MatchedLevel = Override.Level;
                }
            }
        }

        if (MatchedLevel.has_value())
        {
            if (*MatchedLevel == LintOverrideLevel::Allow)
            {
                return false;
            }
            if (*MatchedLevel == LintOverrideLevel::Deny)
            {
                Entry.SeverityOverride = core::DiagnosticSeverity::Error;
                ++DeniedWarningCount;
            }
            else
            {
                Entry.SeverityOverride.reset();
            }
        }
        deliver(Entry);
        return true;
    }

    void SemaDiagEmitter::commitCandidateWarnings(CandidateDiagnostics& Result)
    {
        if (CurrentCandidate != nullptr)
        {
            for (BufferedSfinaeWarning& Warning : Result.Warnings)
            {
                CurrentCandidate->Warnings.push_back(std::move(Warning));
            }
        }
        else
        {
            for (BufferedSfinaeWarning& Warning : Result.Warnings)
            {
                static_cast<void>(deliverFormalWarning(std::move(Warning.Diag)));
            }
        }
        Result.Warnings.clear();
    }

    AttemptDiagnostics* SemaDiagEmitter::exchangeAttempt(AttemptDiagnostics* Sink) noexcept
    {
        AttemptDiagnostics* Previous = ActiveAttempt;
        ActiveAttempt = Sink;
        return Previous;
    }

    void SemaDiagEmitter::finishAttempt(AttemptDiagnostics& Segment, AttemptDisposition Disposition)
    {
        if (Disposition == AttemptDisposition::Discard)
        {
            Segment.Entries.clear();
            return;
        }
        if (Disposition == AttemptDisposition::Retain)
        {
            return;
        }
        for (const core::Diagnostic& Entry : Segment.Entries)
        {
            deliver(Entry);
        }
        Segment.Entries.clear();
    }

    void SemaDiagEmitter::deliver(const core::Diagnostic& Entry)
    {
        if (ActiveAttempt != nullptr)
        {
            ActiveAttempt->Entries.push_back(Entry);
            return;
        }
        Engine.report(Entry);
    }

    CandidateDiagnostics* SemaDiagEmitter::currentCandidate() const noexcept
    {
        return CurrentCandidate;
    }

    bool SemaDiagEmitter::inSfinaeTrap() const noexcept
    {
        return TopTrap != nullptr;
    }

    std::uint64_t SemaDiagEmitter::hardErrorCount() const noexcept
    {
        return HardErrorCount;
    }

    std::uint64_t SemaDiagEmitter::deniedWarningCount() const noexcept
    {
        return DeniedWarningCount;
    }
} // namespace ink::sema
