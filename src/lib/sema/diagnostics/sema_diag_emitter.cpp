#include "ink/sema/diagnostics/sema_diag_emitter.h"

#include "ink/core/diagnostic/diagnostic_formatter.h"
#include "ink/core/support/core_define.h"
#include "ink/core/support/macro_utils.h"

#include <algorithm>
#include <utility>

namespace ink::sema
{
    CandidateEffectScope::CandidateEffectScope(SemaDiagEmitter& Emitter, CandidateDiagnostics& Result)
        : Emitter(Emitter),
          ActiveCandidate(&Result)
    {
        Emitter.CandidateStack.push_back(&Result);
    }

    CandidateEffectScope::~CandidateEffectScope() noexcept
    {
        INK_CHECK(!Emitter.CandidateStack.empty() && Emitter.CandidateStack.back() == ActiveCandidate);
        if (!Emitter.CandidateStack.empty())
        {
            Emitter.CandidateStack.pop_back();
        }
    }

    CandidateSuspendGuard::CandidateSuspendGuard(SemaDiagEmitter& Emitter) noexcept
        : Emitter(Emitter),
          SavedCandidates(std::move(Emitter.CandidateStack))
    {
        Emitter.CandidateStack.clear();
    }

    CandidateSuspendGuard::~CandidateSuspendGuard() noexcept
    {
        Emitter.CandidateStack = std::move(SavedCandidates);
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

    SemaDiagEmitter::SemaDiagEmitter(core::DiagnosticEngine& Engine, const LintRegistry& Lints, const LintScopeStack& ActiveLintScopes, std::span<const core::LintOverrideEntry> LintOverrides, core::CancellationToken Cancel)
        : Engine(Engine),
          Lints(Lints),
          ActiveLintScopes(ActiveLintScopes),
          HasCancellationToken(Cancel.valid())
    {
        if (HasCancellationToken)
        {
            exchangeAttempt(&Request);
        }
        std::vector<std::string> UnknownLintNames;
        for (const core::LintOverrideEntry& Override : LintOverrides)
        {
            const std::optional<std::uint64_t> OverrideMask = Lints.resolveLintMask(Override.LintName);
            if (!OverrideMask.has_value())
            {
                if (!Lints.isExtension(Override.LintName))
                {
                    UnknownLintNames.push_back(Override.LintName);
                }
                continue;
            }
            const std::uint64_t Bits = *OverrideMask;
            if (Override.Level == core::LintOverrideLevel::Allow)
            {
                AllowOverrideMask |= Bits;
                DenyOverrideMask &= ~Bits;
            }
            else if (Override.Level == core::LintOverrideLevel::Deny)
            {
                DenyOverrideMask |= Bits;
                AllowOverrideMask &= ~Bits;
            }
            else
            {
                AllowOverrideMask &= ~Bits;
                DenyOverrideMask &= ~Bits;
            }
        }
        // Configuration diagnostics have no source and use the final override policy.
        for (const std::string& UnknownName : UnknownLintNames)
        {
            reportWarning<core::DiagnosticKind::SemaWarnUnknownLint>({}, {}, UnknownName);
        }
    }

    void SemaDiagEmitter::finishRequest(bool Cancelled)
    {
        INK_RETURN_IF(!HasCancellationToken);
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
        if (ActiveAttempt != nullptr)
        {
            ++ActiveAttempt->HardErrors;
        }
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
        INK_RETURN_IF(Bit.has_value() && ActiveLintScopes.isAllowed(*Bit), false);
        CandidateDiagnostics* Current = currentCandidate();
        INK_RETURN_IF(Entry.Kind == core::DiagnosticKind::SemaUserCompileWarning || Current == nullptr, deliverFormalWarning(std::move(Entry)));
        Current->Warnings.push_back(BufferedSfinaeWarning{std::move(Entry)});
        return true;
    }

    bool SemaDiagEmitter::deliverFormalWarning(core::Diagnostic Entry)
    {
        const std::optional<std::uint16_t> Bit = Lints.bitForDiagnostic(Entry.Kind);
        if (Bit.has_value())
        {
            const std::uint64_t BitMask = std::uint64_t{1U} << *Bit;
            INK_RETURN_IF((AllowOverrideMask & BitMask) != 0U, false);
            if ((DenyOverrideMask & BitMask) != 0U)
            {
                Entry.SeverityOverride = core::DiagnosticSeverity::Error;
                ++DeniedWarningCount;
                if (ActiveAttempt != nullptr)
                {
                    ++ActiveAttempt->DeniedWarnings;
                }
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
        INK_CHECK(!std::ranges::contains(CandidateStack, &Result));
        if (CandidateDiagnostics* Current = currentCandidate(); Current != nullptr)
        {
            for (BufferedSfinaeWarning& Warning : Result.Warnings)
            {
                Current->Warnings.push_back(std::move(Warning));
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
        INK_CHECK(ActiveAttempt != &Segment);
        if (Disposition == AttemptDisposition::Discard)
        {
            HardErrorCount = HardErrorCount >= Segment.HardErrors ? HardErrorCount - Segment.HardErrors : 0U;
            DeniedWarningCount = DeniedWarningCount >= Segment.DeniedWarnings ? DeniedWarningCount - Segment.DeniedWarnings : 0U;
            Segment.Entries.clear();
            Segment.HardErrors = 0U;
            Segment.DeniedWarnings = 0U;
            return;
        }
        INK_RETURN_IF(Disposition == AttemptDisposition::Retain);
        if (ActiveAttempt != nullptr)
        {
            ActiveAttempt->HardErrors += Segment.HardErrors;
            ActiveAttempt->DeniedWarnings += Segment.DeniedWarnings;
        }
        for (core::Diagnostic& Entry : Segment.Entries)
        {
            deliver(std::move(Entry));
        }
        Segment.Entries.clear();
        Segment.HardErrors = 0U;
        Segment.DeniedWarnings = 0U;
    }

    void SemaDiagEmitter::deliver(core::Diagnostic Entry)
    {
        if (ActiveAttempt != nullptr)
        {
            ActiveAttempt->Entries.push_back(std::move(Entry));
            return;
        }
        Engine.report(std::move(Entry));
    }

    CandidateDiagnostics* SemaDiagEmitter::currentCandidate() const noexcept
    {
        return CandidateStack.empty() ? nullptr : CandidateStack.back();
    }

    std::span<CandidateDiagnostics* const> SemaDiagEmitter::candidateStack() const noexcept
    {
        return CandidateStack;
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

    AttemptScopeGuard::AttemptScopeGuard(SemaDiagEmitter& Emitter, AttemptDiagnostics& Segment) noexcept
        : Emitter(Emitter),
          Segment(Segment),
          Previous(Emitter.exchangeAttempt(&Segment))
    {
    }

    AttemptScopeGuard::~AttemptScopeGuard() noexcept
    {
        if (!Finished)
        {
            finish(AttemptDisposition::Discard);
        }
    }

    void AttemptScopeGuard::finish(AttemptDisposition Disposition)
    {
        INK_RETURN_IF(Finished);
        Finished = true;
        Emitter.exchangeAttempt(Previous);
        Emitter.finishAttempt(Segment, Disposition);
    }
} // namespace ink::sema
