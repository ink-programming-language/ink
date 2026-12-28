#ifndef INK_SEMA_TYPES_NOMINAL_CHECKER_H
#define INK_SEMA_TYPES_NOMINAL_CHECKER_H

#include "ink/hir/layout.h"
#include "ink/sema/session/sema_ids.h"

#include <span>

namespace ink::sema
{
    class SemaSession;
    class TypeResolver;
    struct SemDeclHeader;
    struct ExpandedContainer;

    class NominalChecker final
    {
        public:
            NominalChecker(SemaSession& Session, TypeResolver& Types);
            bool checkDeclarations(std::span<const SemDeclHeader* const> Declarations);
            bool checkNominalInstance(hir::DefId NominalDef, const hir::MonomorphKey* InstanceKey);
            bool validateExtensions(std::span<const SemDeclHeader* const> Declarations);
            bool checkHierarchies(std::span<const SemDeclHeader* const> Declarations);
            bool checkSingleHierarchy(hir::TypeId Type);
            bool checkExtensionMembers(const ExpandedContainer& Members, hir::TypeId Target);
            bool checkExtensionConflicts(std::span<const ModuleId> Modules, std::span<const SemDeclHeader* const> Declarations);

        private:
            bool buildInfo(const SemDeclHeader& Header, hir::TypeId Type, hir::TypeId DirectBase, std::span<const hir::TypeId> DirectInterfaces, const hir::MonomorphKey* InstanceKey = nullptr);
            void propagateFlags(std::span<const hir::TypeId> Nominals);
            SemaSession& Session;
            TypeResolver& Types;
    };
} // namespace ink::sema

#endif
