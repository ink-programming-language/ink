#ifndef INK_SEMA_RESOLVE_LABEL_SCOPE_STACK_H
#define INK_SEMA_RESOLVE_LABEL_SCOPE_STACK_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/name/name.h"
#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/hir/hir_module.h"
#include "ink/sema/resolve/hygiene_table.h"
#include "ink/sema/session/sema_ids.h"

#include <cstdint>
#include <expected>
#include <vector>

namespace ink::sema
{
    class SemaDiagEmitter;

    enum class LabelTargetKind : std::uint8_t
    {
        RuntimeLoop,
        RuntimeSwitch,
        RuntimeBranch,
        ComptimeForBlock,
        ComptimeForSplice,
        LabelNamespaceBarrier,
        JumpOnlyBarrier,
    };

    struct ActiveLabelFrame
    {
            core::Name Label = core::NAME_None;
            HygieneId LabelHygiene;
            LabelTargetKind Kind = LabelTargetKind::RuntimeLoop;
            std::uint32_t LoopOrSwitchId = 0;
            hir::CleanupScopeId TargetCleanupScope;
            std::uint32_t ContinueLoopOrSwitchId = 0;
            hir::CleanupScopeId ContinueCleanupScope;
            core::SourceId Source;
            core::SourceRange Span;
    };

    class LabelScopeStack final
    {
        public:
            bool pushTarget(ActiveLabelFrame Frame, SemaDiagEmitter& Emitter, const HygieneTable& Hygiene);
            void pushRuntimeBranch(core::SourceId Source, core::SourceRange Span);
            void pushLabelNamespaceBarrier(core::SourceId Source, core::SourceRange Span);
            void pushJumpOnlyBarrier(core::SourceId Source, core::SourceRange Span);
            void pop() noexcept;

            std::expected<const ActiveLabelFrame*, core::Diagnostic> resolveBreakOrContinue(bool IsComptimeJump, bool IsContinue, core::Name OptionalLabel, HygieneId UseHygiene, core::SourceId UseSource, core::SourceRange UseSpan, const HygieneTable& Hygiene) const;

        private:
            std::vector<ActiveLabelFrame> Stack;
    };
} // namespace ink::sema

#endif
