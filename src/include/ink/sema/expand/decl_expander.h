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
#include <functional>
#include <map>
#include <span>
#include <tuple>

namespace ink::sema
{
    class SemaSession;
    class ExpansionBudget;
    class ExpansionQuery;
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
            std::uint32_t LoopId = 0;
    };

    struct ComptimeForResumeState;

    class DeclExpander final : public AttributeSummaryReader
    {
        public:
            DeclExpander(SemaSession& Session, ExpansionBudget& Evaluator, AttributeResolver& AttrResolver, BuiltinAttrDecoder& AttrDecoder);

            void setServices(const SemaServices* NewServices) noexcept
            {
                Services = NewServices;
            }

            void setDecoratorEngine(DecoratorEngine* Engine) noexcept
            {
                Decorators = Engine;
            }

            bool expandGeneratedDecls(ExpandedContainer& Record, ScopeId EvalScope, std::span<const frontend::ast::Decl* const> Decls, HygieneId BatchHygiene, std::span<const ExpansionPoint> Chain);
            bool expandLocalFunction(ExpandedContainer& Record, const frontend::ast::FuncDecl& Function, HygieneId Hygiene);
            bool expandLocalDecl(ExpandedContainer& Record, const frontend::ast::Decl& Decl, HygieneId Hygiene, const hir::MonomorphKey* HostInstance);
            bool expandInstanceAuxiliaryPlan(InstanceOutputPlan& Plan);

            static void registerBuiltinAttributes(SemaSession& Session, ModuleId BuiltinModule);
            static void registerBuiltinPrimitives(SemaSession& Session, ModuleId BuiltinModule);
            static bool bindBuiltinModuleDeclarations(SemaSession& Session, ModuleId BuiltinModule);
            static bool bindCoreModuleDeclarations(SemaSession& Session, std::span<const ModuleId> CoreModules);
            static bool bindTaskModuleDeclarations(SemaSession& Session, ModuleId TaskModule);
            static bool bindIterModuleDeclarations(SemaSession& Session, ModuleId IterModule);
            static bool bindCollectionsModuleDeclarations(SemaSession& Session, ModuleId CollectionsModule);
            static bool bindAtomicModuleDeclarations(SemaSession& Session, ModuleId AtomicModule);
            static bool bindConcurrencyModuleDeclarations(SemaSession& Session, ModuleId ConcurrencyModule);
            static bool bindDebugModuleDeclarations(SemaSession& Session, ModuleId DebugModule);
            static bool bindTaskSyncModuleDeclarations(SemaSession& Session, ModuleId TaskSyncModule);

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
            static SemDeclKind methodKind(const frontend::ast::FuncDecl& Fn, core::Name ResolvedName);
            struct PendingContainerEntry
            {
                    ModuleId ModId;
                    SourceModuleProvider* SrcMod = nullptr;
                    ExpandedContainer* Record = nullptr;
                    HygieneId BaseHygiene;
                    std::span<const ExpansionPoint> Chain;
                    ExpansionQuery* Query = nullptr;
                    bool Failed = false;
            };

            struct OrdinaryDeclRegistrationContext
            {
                    ExpandedContainer& Record;
                    ModuleId OwnerMod;
                    core::SourceId Source;
                    ScopeId EvalScope;
                    HygieneId BaseHygiene;
                    HygieneId CallSiteHygiene;
                    std::span<const ExpansionPoint> Chain;
                    bool SelectTests = false;
                    const BuiltinImportAliases* Aliases = nullptr;
                    bool DeferDynamicNames = false;
                    std::function<std::optional<core::Name>(const frontend::ast::DynamicIdentExpr*)> ResolveDynamicName;
            };

            ExpandControlFlow registerOrdinaryDecl(const OrdinaryDeclRegistrationContext& Context, const frontend::ast::Decl* DeclNode);
            const DeclAttrSummary* decodeSourceAttributes(const SemDeclHeader& Header, SemDeclHeader* Initial) const;
            bool evaluateDeclarationAttributes(const ExpandedContainer& Record, std::size_t StartIndex = 0U);
            bool expandBaseItems(ExpandedContainer& Record, ScopeId EvalScope, std::span<const frontend::ast::BaseItem> RawBases, HygieneId BaseHygiene, std::span<const ExpansionPoint> Chain, core::SourceId Source);
            ExpandDeclControlResult expandDeclList(ExpandedContainer& Record, ScopeId EvalScope, std::span<const frontend::ast::Decl* const> RawDecls, HygieneId BaseHygiene, std::span<const ExpansionPoint> Chain, bool InsideTemplateDef, LabelScopeStack& LocalLabels, std::uint32_t& NextLoopId, HygieneId CallSiteHygiene = {}, ComptimeForResumeState* ForResume = nullptr);
            enum class ExpansionPass : std::uint8_t
            {
                All,
                MetaDeclarations,
                TemplateDefinition,
            };
            bool expandWorkItemsToFixedPoint(std::span<PendingContainerEntry> Containers, std::span<const ModuleId> SccModules, ExpansionPass Pass = ExpansionPass::All);
            bool expandNominalBody(const SemDeclHeader& Header, ExpandedContainer* OwningModuleRecord = nullptr);
            bool expandExtendBody(const SemDeclHeader& Header, ExpandedContainer* OwningModuleRecord = nullptr);
            bool applyDeclDecorators(hir::DefId TargetDecl, ScopeId LookupScope, DeclContainerKind OwnerContainerKind, bool TargetIsInsideLocalType, const hir::MonomorphKey* ActiveHostInstance, ModuleId RequestorModule, ExpandedContainer& OwnerContainer, ExpandedContainer* SelfBodyContainer, ExpandedContainer* OwningModuleRecord);
            bool preregisterTemplateContainerMembers(const SemDeclHeader& Header, ExpandedContainer& Module);
            void assignDeterministicExpandedOrders(ExpandedContainer& Record);

            SemaSession& Session;
            ExpansionBudget& Evaluator;
            // Queued output from one expansion may be processed in later batches.
            using ChainKey = std::tuple<std::uint32_t, std::uint32_t, const hir::MonomorphKey*>;
            std::map<ChainKey, std::uint64_t> ChainSteps;
            AttributeResolver& AttrResolver;
            BuiltinAttrDecoder& AttrDecoder;
            DecoratorEngine* Decorators = nullptr;
            const SemaServices* Services = nullptr;
            ModulePathResolver Paths;
            ImportBinder Imports;
    };
} // namespace ink::sema

#endif
