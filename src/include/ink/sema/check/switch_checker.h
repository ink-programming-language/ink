#ifndef INK_SEMA_CHECK_SWITCH_CHECKER_H
#define INK_SEMA_CHECK_SWITCH_CHECKER_H

#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/frontend/ast/ast_stmt.h"
#include "ink/hir/hir_stmt.h"
#include "ink/hir/types.h"
#include "ink/sema/comptime/comptime_value.h"

#include <functional>
#include <optional>
#include <vector>

namespace ink::sema
{
    class SemaSession;

    using CaseConstEvalCallback = std::function<std::optional<hir::ConstValId>(const frontend::ast::Expr*, hir::TypeId)>;

    struct CheckedSwitchResult
    {
            bool Succeeded = false;
            bool IsStringSwitch = false;
            bool CasesCoverFullDomain = false;
            std::vector<std::vector<hir::HirSwitchPattern>> ArmPatterns;
            std::optional<std::size_t> DefaultArmIndex;
    };

    class SwitchChecker final
    {
        public:
            explicit SwitchChecker(SemaSession& Session);

            CheckedSwitchResult checkSwitchArms(hir::TypeId ScrutineeType, std::span<const frontend::ast::SwitchArm> Arms, core::SourceId Source, core::SourceRange SwitchSpan, const CaseConstEvalCallback& EvalConst) const;

        private:
            SemaSession& Session;
    };
} // namespace ink::sema

#endif
