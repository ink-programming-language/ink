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
#include "ink/sema/session/sema_services.h"

#include <cstdint>
#include <expected>
#include <span>

namespace ink::sema
{
    class SemaSession;
    class AttributeResolver;
    class BuiltinAttrDecoder;
    class DecoratorEngine;
    class LabelScopeStack;

    enum class ExpandControlFlow : std::uint8_t
    {
        Normal = 0,
        Break,
        Continue,
        Deferred,
        Error,
    };

    struct ExpandDeclControlResult
    {
            ExpandControlFlow Flow = ExpandControlFlow::Normal;
            core::Name TargetLabel = core::NAME_None;
            HygieneId LabelHygiene;
    };

    struct ComptimeForResumeState;

    class DeclExpander final : public AttributeSummaryReader
    {
        public:
            DeclExpander(SemaSession& Session, AttributeResolver& AttrResolver, BuiltinAttrDecoder& AttrDecoder);

            void setServices(const SemaServices* NewServices) noexcept
            {
                Services = NewServices;
            }

            void setDecoratorEngine(DecoratorEngine* Engine) noexcept
            {
                Decorators = Engine;
            }

            bool expandGeneratedDecls(ExpandedContainer& Record, ScopeId EvalScope, std::span<const frontend::ast::Decl* const> Decls, HygieneId BatchHygiene, std::span<const ExpansionPoint> Chain);
            bool expandInstanceAuxiliaryPlan(InstanceOutputPlan& Plan);

            static void registerBuiltinAttributes(SemaSession& Session, ModuleId BuiltinModule);
            static void registerBuiltinPrimitives(SemaSession& Session, ModuleId BuiltinModule);
            static bool bindBuiltinModuleDeclarations(SemaSession& Session, ModuleId BuiltinModule);
            static bool bindCoreModuleDeclarations(SemaSession& Session, std::span<const ModuleId> CoreModules);
            static bool bindTaskModuleDeclarations(SemaSession& Session, ModuleId TaskModule);
            static bool bindIterModuleDeclarations(SemaSession& Session, ModuleId IterModule);

            bool preregisterStaticDecls(ExpandedContainer& Record, std::span<const frontend::ast::Decl* const> RawDecls, HygieneId BaseHygiene, std::span<const ExpansionPoint> Chain = {});
            bool expandInstantiatedContainer(hir::DefId ContainerDef, const hir::MonomorphKey* InstanceKey, ScopeId SubstScope, const TemplateSkeleton& Skeleton);
            bool collectModuleImports(ModuleId Module);
            bool expandModuleScc(std::span<const ModuleId> SccModules);
            bool validateDeclContextRules(DeclContainerKind ContainerKind, bool IsInsideLocalType, hir::DefId MemberDef);
            const DeclAttrSummary* readDeclarationAttributes(const SemDeclHeader& Header) const override;
            std::optional<FuncTypeAttrSummary> readFunctionTypeAttributes(const frontend::ast::FuncType& Node, ScopeId Scope, core::SourceId Source) const override;

            const ExpandedContainer* findExpandedContainer(hir::DefId ContainerDef, const hir::MonomorphKey* InstanceKey = nullptr) const noexcept;
            std::expected<const ExpandedContainer*, ModuleLoadError> getExpandedContainer(hir::DefId ContainerDef, const hir::MonomorphKey* InstanceKey = nullptr);

        private:
            struct PendingContainerEntry
            {
                    ModuleId ModId;
                    SourceModuleProvider* SrcMod = nullptr;
                    ExpandedContainer* Record = nullptr;
                    HygieneId BaseHygiene;
                    std::span<const ExpansionPoint> Chain;
            };

            const DeclAttrSummary* decodeSourceAttributes(const SemDeclHeader& Header, SemDeclHeader* Initial) const;
            bool evaluateDeclarationAttributes(const ExpandedContainer& Record, std::size_t StartIndex = 0U);
            bool expandBaseItems(ExpandedContainer& Record, ScopeId EvalScope, std::span<const frontend::ast::BaseItem> RawBases, HygieneId BaseHygiene, std::span<const ExpansionPoint> Chain, core::SourceId Source);
            ExpandDeclControlResult expandDeclList(ExpandedContainer& Record, ScopeId EvalScope, std::span<const frontend::ast::Decl* const> RawDecls, HygieneId BaseHygiene, std::span<const ExpansionPoint> Chain, bool InsideTemplateDef, LabelScopeStack& LocalLabels, std::uint64_t& StepCounter, HygieneId CallSiteHygiene = {}, ComptimeForResumeState* ForResume = nullptr);
            bool expandWorkItemsToFixedPoint(std::span<PendingContainerEntry> Containers, std::span<const ModuleId> SccModules);
            bool expandNominalBody(const SemDeclHeader& Header, ExpandedContainer* OwningModuleRecord = nullptr);
            bool expandExtendBody(const SemDeclHeader& Header, ExpandedContainer* OwningModuleRecord = nullptr);
            bool applyDeclDecorators(hir::DefId TargetDecl, ScopeId LookupScope, DeclContainerKind OwnerContainerKind, bool TargetIsInsideLocalType, const hir::MonomorphKey* ActiveHostInstance, ModuleId RequestorModule, ExpandedContainer& OwnerContainer, ExpandedContainer* SelfBodyContainer, ExpandedContainer* OwningModuleRecord);
            void preregisterTemplateContainerMembers(const SemDeclHeader& Header);
            void assignDeterministicExpandedOrders(ExpandedContainer& Record);

            SemaSession& Session;
            AttributeResolver& AttrResolver;
            BuiltinAttrDecoder& AttrDecoder;
            DecoratorEngine* Decorators = nullptr;
            const SemaServices* Services = nullptr;
            ModulePathResolver Paths;
            ImportBinder Imports;
    };
} // namespace ink::sema

#endif
