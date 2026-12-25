#ifndef INK_SEMA_RESOLVE_VISIBILITY_CHECKER_H
#define INK_SEMA_RESOLVE_VISIBILITY_CHECKER_H

#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/hir/types.h"
#include "ink/sema/session/sema_ids.h"

namespace ink::sema
{
    class SemaSession;

    struct VisibilityAccessContext
    {
            ModuleId FromModule;
            ModuleId DefinitionSiteOriginModule;
            hir::TypeId AccessHostType;
            bool IgnoreForDeinit = false;
            bool IsAdoptedInterfaceDefault = false;
            bool IsComptimeDefinitionSiteAccess = false;
    };

    class VisibilityChecker final
    {
        public:
            explicit VisibilityChecker(SemaSession& Session);

            bool canAccess(hir::DefId TargetDecl, const VisibilityAccessContext& Access) const noexcept;
            bool checkAccessOrDiagnose(hir::DefId TargetDecl, const VisibilityAccessContext& Access, core::SourceId UseSource, core::SourceRange UseSpan) const;

            bool checkPublicSignatureConsistency(InstantiatedDeclKey Decl) const;

        private:
            SemaSession& Session;
    };
} // namespace ink::sema

#endif
