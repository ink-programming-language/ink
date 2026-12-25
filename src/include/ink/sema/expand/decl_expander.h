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

#include <cstdint>
#include <deque>
#include <expected>
#include <optional>
#include <span>
#include <unordered_map>
#include <vector>

namespace ink::sema
{
    class SemaSession;
    class AttributeResolver;
    class BuiltinAttrDecoder;

    enum class DeclContainerKind : std::uint8_t
    {
        ModuleTopLevel,
        StructBody,
        ClassBody,
        UnionBody,
        EnumBody,
        InterfaceBody,
        ExtendBody,
        LocalBlock,
    };

    struct ExpandedBaseItem
    {
            const frontend::ast::BaseType* BaseAst = nullptr;
            HygieneId Hygiene;
            std::span<const ExpansionPoint> ExpansionChain;
    };

    struct ExpandedDeclPosition
    {
            const ExpandedDeclPosition* Parent = nullptr;
            std::optional<std::uint32_t> ExpandedOrder;
    };

    struct StaticValidationItem
    {
            const frontend::ast::ComptimeBlockDecl* BlockAst = nullptr;
            const frontend::ast::Decorator* DecoratorAst = nullptr;
            hir::DefId TargetDeclDef;
            std::uint32_t DecoratorOrdinal = 0;
            const ExpandedDeclPosition* Position = nullptr;
            ScopeId LexicalScope;
            HygieneId Hygiene;
            std::uint64_t InheritedAllowLintMask = 0;
            std::span<const ExpansionPoint> ExpansionChain;
    };

    template <typename Item>
    struct SignatureItem
    {
            const Item* Syntax = nullptr;
            HygieneId Hygiene;
            std::span<const ExpansionPoint> ExpansionChain;
    };

    template <typename Item>
    struct SignatureSegment
    {
            SignatureItem<Item> Source;
            bool Deferred = false;
            std::span<const SignatureItem<Item>> Items;
    };

    struct ExpandedSignatureSyntax
    {
            InstantiatedDeclKey Owner;
            std::vector<SignatureSegment<frontend::ast::TemplateParam>> TemplateParams;
            std::vector<SignatureSegment<frontend::ast::Param>> Params;
            std::vector<SignatureSegment<frontend::ast::WhereItem>> ExpandedWhereConstraints;
    };

    struct ExpandedContainer
    {
            hir::DefId ContainerDef;
            const hir::MonomorphKey* InstanceKey = nullptr;
            DeclContainerKind Kind = DeclContainerKind::ModuleTopLevel;
            ScopeId ContainerScope;
            std::vector<hir::DefId> OrderedDecls;
            std::deque<ExpandedDeclPosition> DeclarationPositions;
            std::vector<ExpandedBaseItem> ExpandedBases;
            std::unordered_map<InstantiatedDeclKey, const ExpandedSignatureSyntax*, InstantiatedDeclKeyHash> Signatures;
            std::vector<const frontend::ast::Decl*> DeferredPendingDecls;
            std::vector<const StaticValidationItem*> ValidationItems;
            bool ExpansionCompleted = false;
    };

    class DeclExpander final
    {
        public:
            DeclExpander(SemaSession& Session, AttributeResolver& AttrResolver, BuiltinAttrDecoder& AttrDecoder);

            bool preregisterStaticDecls(ExpandedContainer& Record, std::span<const frontend::ast::Decl* const> RawDecls, HygieneId BaseHygiene, std::span<const ExpansionPoint> Chain = {});
            bool collectModuleImports(ModuleId Module);
            bool expandModuleScc(std::span<const ModuleId> SccModules);
            const ExpandedContainer* expandContainerOnDemand(hir::DefId ContainerDef, const hir::MonomorphKey* InstanceKey, core::SourceId TriggerSource, core::SourceRange TriggerSpan);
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
