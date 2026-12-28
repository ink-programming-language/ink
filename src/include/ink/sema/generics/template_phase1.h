#ifndef INK_SEMA_GENERICS_TEMPLATE_PHASE1_H
#define INK_SEMA_GENERICS_TEMPLATE_PHASE1_H

#include "ink/core/name/name.h"
#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/frontend/ast/ast_common.h"
#include "ink/frontend/ast/ast_decl.h"
#include "ink/hir/types.h"
#include "ink/sema/session/sema_ids.h"
#include "ink/sema/session/sema_records.h"
#include "ink/sema/session/sema_services.h"

#include <cstdint>
#include <optional>
#include <unordered_set>
#include <vector>

namespace ink::sema
{
    class SemaSession;
    class TypeResolver;

    class TemplatePhase1Checker final
    {
        public:
            TemplatePhase1Checker(SemaSession& Session, TypeResolver& Types, const SemaServices& Services);

            const TemplateSkeleton* checkTemplateDefinition(hir::DefId TemplateDef, const frontend::ast::Decl* AstDecl, ScopeId DefScope);
            const TemplateSkeleton* findSkeleton(hir::DefId TemplateDef) const noexcept;
            static bool isValidValueGenericParamType(const SemaSession& Session, hir::TypeId Type);
            static bool checkParamListForTemplate(SemaSession& Session, const frontend::ast::ParamList& Params, bool IsGenericFunc, bool IsMethodOfGenericType, core::SourceId Source, core::SourceRange DeclSpan);

        private:
            bool checkTemplateHeader(const frontend::ast::TemplateHeader& Header, hir::DefId TemplateDef, ScopeId DefScope, ScopeId ParamScope, core::SourceId Source, std::vector<TemplateParamDesc>& OutParams, Phase1BindingTable& Bindings, std::uint64_t InheritedLintMask);
            void walkAstForPhase1Bindings(hir::DefId SignatureOwner, const frontend::ast::Decl* AstDecl, ScopeId BodyScope, SyntaxRootId SyntaxRoot, const std::unordered_set<core::Name>& DependentNames, core::SourceId Source, Phase1BindingTable& OutBindings, std::uint32_t& NextOrdinal);
            hir::TypeId walkExprForPhase1Bindings(const frontend::ast::Expr* Expr, ScopeId Scope, SyntaxRootId SyntaxRoot, const std::unordered_set<core::Name>& DependentNames, core::SourceId Source, Phase1BindingTable& OutBindings, std::uint32_t& NextOrdinal, bool IsTypeContext, std::optional<hir::TypeId> Expected = std::nullopt);
            void walkTypeForPhase1Bindings(const frontend::ast::TypeNode* Node, ScopeId Scope, SyntaxRootId SyntaxRoot, const std::unordered_set<core::Name>& DependentNames, core::SourceId Source, Phase1BindingTable& OutBindings, std::uint32_t& NextOrdinal);
            void walkStmtForPhase1Bindings(const frontend::ast::Stmt* Stmt, ScopeId Scope, SyntaxRootId SyntaxRoot, const std::unordered_set<core::Name>& DependentNames, core::SourceId Source, Phase1BindingTable& OutBindings, std::uint32_t& NextOrdinal, hir::TypeId ReturnType = {});
            void collectDeducibleParamNames(const frontend::ast::TypeNode* Node, std::unordered_set<core::Name>& OutNames) const;
            void collectDeducibleParamNamesFromExpr(const frontend::ast::Expr* Expr, std::unordered_set<core::Name>& OutNames) const;

            SemaSession& Session;
            TypeResolver& Types;
            const SemaServices& Services;
    };
} // namespace ink::sema

#endif
