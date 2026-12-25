#ifndef INK_SEMA_EXPAND_DECL_EXPANDER_H
#define INK_SEMA_EXPAND_DECL_EXPANDER_H

#include "ink/core/name/name.h"
#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/frontend/ast/ast_common.h"
#include "ink/frontend/ast/ast_decl.h"
#include "ink/hir/types.h"
#include "ink/sema/resolve/module_graph.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_ids.h"
#include "ink/sema/session/sema_records.h"

#include <cstdint>
#include <expected>
#include <span>

namespace ink::sema
{
    class SemaSession;
    class AttributeResolver;
    class BuiltinAttrDecoder;

    class DeclExpander final
    {
        public:
            DeclExpander(SemaSession& Session, AttributeResolver& AttrResolver, BuiltinAttrDecoder& AttrDecoder);

            static void registerBuiltinAttributes(SemaSession& Session, ModuleId BuiltinModule);

            bool preregisterStaticDecls(ExpandedContainer& Record, std::span<const frontend::ast::Decl* const> RawDecls, HygieneId BaseHygiene, std::span<const ExpansionPoint> Chain = {});
            bool collectModuleImports(ModuleId Module);
            bool expandModuleScc(std::span<const ModuleId> SccModules);
            bool validateDeclContextRules(DeclContainerKind ContainerKind, bool IsInsideLocalType, hir::DefId MemberDef);

            const ExpandedContainer* findExpandedContainer(hir::DefId ContainerDef, const hir::MonomorphKey* InstanceKey = nullptr) const noexcept;
            std::expected<const ExpandedContainer*, ModuleLoadError> getExpandedContainer(hir::DefId ContainerDef, const hir::MonomorphKey* InstanceKey = nullptr);

        private:
            void assignDeterministicExpandedOrders(ExpandedContainer& Record);

            SemaSession& Session;
            AttributeResolver& AttrResolver;
            BuiltinAttrDecoder& AttrDecoder;
            ModulePathResolver Paths;
            ImportBinder Imports;
    };
} // namespace ink::sema

#endif
