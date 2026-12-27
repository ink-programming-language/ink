#include "ink/sema/resolve/label_scope_stack.h"

#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/name/name_pool.h"
#include "ink/core/support/expected.h"
#include "ink/sema/diagnostics/sema_diag_emitter.h"

namespace ink::sema
{
    bool LabelScopeStack::pushTarget(ActiveLabelFrame Frame, SemaDiagEmitter& Emitter, const HygieneTable& Hygiene)
    {
        if (Frame.Label != core::NAME_None)
        {
            for (auto It = Stack.rbegin(); It != Stack.rend(); ++It)
            {
                if (It->Kind == LabelTargetKind::LabelNamespaceBarrier)
                {
                    break;
                }
                if (It->Label == Frame.Label && Hygiene.sameExpansionContext(It->LabelHygiene, Frame.LabelHygiene))
                {
                    const std::string NameText(core::NamePool::instance().text(Frame.Label));
                    const std::array<core::DiagnosticRelatedInformation, 1> Notes = {core::DiagnosticRelatedInformation{core::DiagnosticRelatedKind::PreviousDeclaration, It->Source, It->Span, {}}};
                    Emitter.emitError<core::DiagnosticKind::SemaDuplicateLoopLabel>(Frame.Source, Frame.Span, Notes, NameText);
                    return false;
                }
            }
        }
        Stack.push_back(Frame);
        return true;
    }

    void LabelScopeStack::pushRuntimeBranch(core::SourceId Source, core::SourceRange Span)
    {
        ActiveLabelFrame Frame;
        Frame.Kind = LabelTargetKind::RuntimeBranch;
        Frame.Source = Source;
        Frame.Span = Span;
        Stack.push_back(Frame);
    }

    void LabelScopeStack::pushLabelNamespaceBarrier(core::SourceId Source, core::SourceRange Span)
    {
        ActiveLabelFrame Frame;
        Frame.Kind = LabelTargetKind::LabelNamespaceBarrier;
        Frame.Source = Source;
        Frame.Span = Span;
        Stack.push_back(Frame);
    }

    void LabelScopeStack::pushJumpOnlyBarrier(core::SourceId Source, core::SourceRange Span)
    {
        ActiveLabelFrame Frame;
        Frame.Kind = LabelTargetKind::JumpOnlyBarrier;
        Frame.Source = Source;
        Frame.Span = Span;
        Stack.push_back(Frame);
    }

    void LabelScopeStack::pop() noexcept
    {
        if (!Stack.empty())
        {
            Stack.pop_back();
        }
    }

    std::expected<const ActiveLabelFrame*, core::Diagnostic> LabelScopeStack::resolveBreakOrContinue(bool IsComptimeJump, bool IsContinue, core::Name OptionalLabel, HygieneId UseHygiene, core::SourceId UseSource, core::SourceRange UseSpan, const HygieneTable& Hygiene) const
    {
        const std::string Keyword = IsComptimeJump ? (IsContinue ? "comptime continue" : "comptime break") : (IsContinue ? "continue" : "break");
        const auto BoundaryError = [&]()
        {
            return core::makeDiagnosticBuilder<core::DiagnosticKind::SemaControlFlowCrossesBoundary>(UseSpan, Keyword).source(UseSource).build();
        };
        bool CrossedBarrier = false;
        bool CrossedRuntimeForComptime = false;

        for (auto It = Stack.rbegin(); It != Stack.rend(); ++It)
        {
            const ActiveLabelFrame& Frame = *It;
            if (Frame.Kind == LabelTargetKind::LabelNamespaceBarrier)
            {
                if (OptionalLabel != core::NAME_None)
                {
                    break;
                }
                CrossedBarrier = true;
                continue;
            }
            if (Frame.Kind == LabelTargetKind::JumpOnlyBarrier)
            {
                CrossedBarrier = true;
                continue;
            }
            if (Frame.Kind == LabelTargetKind::RuntimeBranch)
            {
                if (IsComptimeJump)
                {
                    CrossedRuntimeForComptime = true;
                }
                continue;
            }

            const bool IsComptimeLoop = Frame.Kind == LabelTargetKind::ComptimeForBlock || Frame.Kind == LabelTargetKind::ComptimeForSplice;
            const bool IsRuntimeLoop = Frame.Kind == LabelTargetKind::RuntimeLoop;
            const bool IsRuntimeSwitch = Frame.Kind == LabelTargetKind::RuntimeSwitch;

            if (OptionalLabel != core::NAME_None)
            {
                if (Frame.Label == OptionalLabel && Hygiene.isSubsetCompatible(Frame.LabelHygiene, UseHygiene))
                {
                    INK_RETURN_UNEXPECTED_IF(CrossedBarrier, BoundaryError());
                    if (IsComptimeJump)
                    {
                        INK_RETURN_UNEXPECTED_IF(!IsComptimeLoop, core::makeDiagnosticBuilder<core::DiagnosticKind::SemaComptimeForInvalidJump>(UseSpan, Keyword, "comptime jump can only target a 'comptime for' loop").source(UseSource).build());
                        INK_RETURN_UNEXPECTED_IF(CrossedRuntimeForComptime, core::makeDiagnosticBuilder<core::DiagnosticKind::SemaComptimeForInvalidJump>(UseSpan, Keyword, "comptime jump cannot cross a runtime branch or loop").source(UseSource).build());
                        return &Frame;
                    }
                    INK_RETURN_UNEXPECTED_IF(Frame.Kind == LabelTargetKind::ComptimeForSplice, core::makeDiagnosticBuilder<core::DiagnosticKind::SemaComptimeForInvalidJump>(UseSpan, Keyword, "runtime jump cannot target a splice-body 'comptime for' loop").source(UseSource).build());
                    INK_RETURN_UNEXPECTED_IF(IsContinue && IsRuntimeSwitch, core::makeDiagnosticBuilder<core::DiagnosticKind::SemaUndefinedBreakContinueTarget>(UseSpan, Keyword, std::string(core::NamePool::instance().text(OptionalLabel))).source(UseSource).build());
                    return &Frame;
                }
                if (IsComptimeJump && (IsRuntimeLoop || IsRuntimeSwitch))
                {
                    CrossedRuntimeForComptime = true;
                }
                continue;
            }

            if (IsComptimeJump)
            {
                if (IsComptimeLoop)
                {
                    INK_RETURN_UNEXPECTED_IF(CrossedBarrier, BoundaryError());
                    INK_RETURN_UNEXPECTED_IF(CrossedRuntimeForComptime, core::makeDiagnosticBuilder<core::DiagnosticKind::SemaComptimeForInvalidJump>(UseSpan, Keyword, "comptime jump cannot cross a runtime branch or loop").source(UseSource).build());
                    return &Frame;
                }
                if (IsRuntimeLoop || IsRuntimeSwitch)
                {
                    CrossedRuntimeForComptime = true;
                }
                continue;
            }

            if (IsRuntimeLoop || (!IsContinue && IsRuntimeSwitch) || Frame.Kind == LabelTargetKind::ComptimeForBlock)
            {
                INK_RETURN_UNEXPECTED_IF(CrossedBarrier, BoundaryError());
                return &Frame;
            }
        }

        const std::string LabelText = OptionalLabel != core::NAME_None ? std::string(core::NamePool::instance().text(OptionalLabel)) : std::string("<unlabeled>");
        return std::unexpected(core::makeDiagnosticBuilder<core::DiagnosticKind::SemaUndefinedBreakContinueTarget>(UseSpan, Keyword, LabelText).source(UseSource).build());
    }
} // namespace ink::sema
