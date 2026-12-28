#ifndef INK_SEMA_EXPAND_DECORATOR_ENGINE_H
#define INK_SEMA_EXPAND_DECORATOR_ENGINE_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/frontend/ast/ast_common.h"
#include "ink/frontend/ast/ast_decl.h"
#include "ink/hir/hir_module.h"
#include "ink/hir/types.h"
#include "ink/sema/session/module_interface.h"
#include "ink/sema/session/sema_ids.h"
#include "ink/sema/session/sema_records.h"

#include <cstddef>
#include <expected>
#include <functional>
#include <optional>
#include <span>
#include <vector>

namespace ink::sema
{
    class SemaSession;
    class ExpansionBudget;
    struct ComptimeValue;
    struct SemaServices;

    struct DecoratorEngineHooks
    {
            std::function<hir::TypeId(const frontend::ast::TypeNode*, ScopeId, bool)> ResolveType;
            std::function<std::optional<hir::ConstValId>(const frontend::ast::Expr*, std::optional<hir::TypeId>, ScopeId, core::SourceId)> EvalConstant;
            std::function<const hir::HirFuncBody*(hir::DefId, const hir::MonomorphKey*, core::SourceId, core::SourceRange)> LowerDecoratorBody;
            std::function<bool(const hir::HirFuncBody*, std::span<const ComptimeValue>, core::SourceId, core::SourceRange, ComptimeValue*)> InvokeDecoratorBody;
            std::function<const hir::MonomorphKey*(hir::DefId, const frontend::ast::Decorator&, ScopeId, core::SourceId)> DeduceGenericDecorator;
            std::function<bool(ExpandedContainer&, ScopeId, std::span<const frontend::ast::Decl* const>, HygieneId, std::span<const ExpansionPoint>)> ExpandGeneratedMembers;
            std::function<void(const hir::MonomorphKey*, std::size_t, ModuleId)> EnqueueInstanceOutput;
            std::function<bool(hir::DefId, const hir::MonomorphKey*, StageViewId, const StageViewRecord*, DecoratorRoleKind, hir::DefId, const frontend::ast::FuncDecl*, hir::TypeId, core::SourceId, core::SourceRange, ComptimeValue&)> BuildExpansionFirstArg;
            std::function<bool(hir::DefId, const hir::MonomorphKey*, hir::TypeId, core::SourceId, core::SourceRange, ComptimeValue&)> BuildValidationFirstArg;
    };

    class DecoratorEngine final
    {
        public:
            explicit DecoratorEngine(SemaSession& Session, ExpansionBudget& Evaluator) noexcept;

            void setHooks(DecoratorEngineHooks Hooks) noexcept;

            bool registerDecoratorDecl(hir::DefId DecoDeclDef, const frontend::ast::DecoratorDecl& AstDecl, ScopeId Scope);
            const DecoratorDef* findDecoratorDef(hir::DefId DecoDeclDef) const noexcept;
            std::expected<const DecoratorDef*, ModuleLoadError> getDecoratorDef(hir::DefId DecoDeclDef);

            bool applyExpansionDecorators(hir::DefId TargetDecl, ScopeId LookupScope, std::span<const frontend::ast::Decorator> Decorators, bool TargetIsTemplateDef, bool TargetIsInsideLocalType, DeclContainerKind OwnerContainerKind, const hir::MonomorphKey* ActiveHostInstance, ModuleId RequestorModule, ExpandedContainer& OwnerContainer, ExpandedContainer* SelfBodyContainer, DecoratorExpansionOutput& OutOutput);
            bool runStaticValidationDecorator(const StaticValidationItem& Item, const hir::MonomorphKey* ActiveInstance);

        private:
            hir::DefId createWrapOriginalImpl(hir::DefId WrapperDef, const frontend::ast::FuncDecl& CurrentAst, const frontend::ast::BlockStmt* CurrentBody, std::uint32_t LayerOrdinal);
            bool evalDecoratorCallArgs(const DecoratorDef& Def, const SemFunctionDetail& FnDetail, const frontend::ast::Decorator& Deco, ScopeId LookupScope, core::SourceId Source, bool TargetIsTemplateDef, const hir::MonomorphKey* ActiveHostInstance, std::vector<ComptimeValue>& OutExtraArgs);
            StageViewRecord captureStageView(hir::DefId TargetDecl, const hir::MonomorphKey* InstanceKey, const ExpandedContainer* Container) const;

            SemaSession& Session;
            ExpansionBudget& Evaluator;
            DecoratorEngineHooks Hooks;
    };
} // namespace ink::sema

#endif
