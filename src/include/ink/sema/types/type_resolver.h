#ifndef INK_SEMA_TYPES_TYPE_RESOLVER_H
#define INK_SEMA_TYPES_TYPE_RESOLVER_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/frontend/ast/ast_type.h"
#include "ink/hir/layout.h"
#include "ink/hir/types.h"
#include "ink/sema/session/query_key.h"
#include "ink/sema/session/sema_ids.h"
#include "ink/sema/session/sema_records.h"
#include "ink/sema/session/sema_services.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace ink::frontend::ast
{
    class ASTContext;
} // namespace ink::frontend::ast

namespace ink::sema
{
    const frontend::ast::NamedType* namedTypeFromExpr(frontend::ast::ASTContext& Context, const frontend::ast::Expr* Expr);
    const frontend::ast::TypeNode* typeSyntaxFromExpr(frontend::ast::ASTContext& Context, const frontend::ast::Expr* Expr);

    class SemaSession;
    struct SemSignatureDetail;
    struct SemParamDetail;
    class LayoutCalculator;
    class FfiValidator;
    struct DeclAttrSummary;
    struct SemDeclHeader;

    enum class TypePositionKind : std::uint8_t
    {
        GeneralTypeExpr,
        TopLevelOrStaticVar,
        LocalVar,
        LocalConst,
        ForInBinding,
        StructOrClassVarField,
        StructOrClassConstField,
        UnionField,
        ValueParam,
        ForwardParam,
        ReturnType,
        PointerPointee,
        ReferenceReferent,
        ArrayOrSliceElement,
        TupleElement,
        NewTarget,
        CastTarget,
        BaseClauseItem,
        ExtendTarget,
    };

    class TypeResolver final
    {
        public:
            TypeResolver(SemaSession& Session, const SemaServices& Services, FfiValidator& Ffi, LayoutCalculator& Layouts);

            const ExpandedContainer* matchExtension(hir::DefId Def, hir::TypeId Type, ModuleId Module, core::SourceId Source, core::SourceRange Span) const;
            hir::TypeId resolveTypeNode(const frontend::ast::TypeNode* Node, ScopeId Scope, HygieneId RefHygiene, TypePositionKind Position, const hir::MonomorphKey* ActiveSubst = nullptr, bool InsideComptimeContext = false);
            hir::TypeId resolveTypeExpr(const frontend::ast::Expr* Expr, ScopeId Scope, HygieneId RefHygiene, TypePositionKind Position, const hir::MonomorphKey* ActiveSubst = nullptr, bool InsideComptimeContext = false);
            hir::TypeId resolveTypeAlias(hir::DefId AliasDef, const hir::MonomorphKey* InstanceKey, core::SourceId UseSource, core::SourceRange UseSpan);
            const DeclAttrSummary* readDeclarationAttributes(const SemDeclHeader& Header);
            void beginNominalResolution();
            bool finishNominalResolution();
            bool expandParameterSyntax(const SemDeclHeader& Header, const hir::MonomorphKey* Instance, ScopeId Scope, const ExpandedSignatureSyntax*& Syntax);
            bool checkParameterDefault(const SemParamDetail& Param, core::SourceId Source, core::SourceRange Span);
            SemSignatureDetail resolvePartialSignature(const SemDeclHeader& Header, const frontend::ast::FuncDecl& Function, const hir::MonomorphKey* HostInstance);
            bool resolveFuncSignature(hir::DefId FuncDef, const hir::MonomorphKey* InstanceKey = nullptr, ScopeId OverrideScope = {});
            hir::TypeId enumTagType(const SemDeclHeader& Owner);
            bool resolveEnumVariant(const SemDeclHeader& Variant);
            bool resolveGlobalDeclType(hir::DefId GlobalDef, const hir::MonomorphKey* InstanceKey = nullptr, ScopeId OverrideScope = {});
            bool validateTypeForPosition(hir::TypeId Type, TypePositionKind Position, bool InsideComptimeContext, core::SourceId Source, core::SourceRange Span) const;

            std::string formatTypeName(hir::TypeId Type) const;

            const SemaServices& services() const noexcept
            {
                return Services;
            }

        private:
            struct Resolution;
            struct CoroutineItem
            {
                    hir::TypeId Type;
                    bool Task;
                    core::SourceId Source;
                    core::SourceRange Span;
            };
            struct DeferredTypeCheck
            {
                    hir::TypeId Type;
                    core::SourceId Source;
                    core::SourceRange Span;
                    std::optional<QueryKey> Owner;
            };
            struct NominalChecks
            {
                    std::vector<CoroutineItem> CoroutineItems;
                    std::vector<DeferredTypeCheck> Layouts;
                    std::vector<DeferredTypeCheck> Callbacks;
            };
            bool validateCoroutineItem(const CoroutineItem& Item) const;
            std::optional<NominalChecks> Deferred;

            ScopeId signatureScope(const SemDeclHeader& Header, const hir::MonomorphKey* InstanceKey, ScopeId OverrideScope);
            std::optional<std::vector<ScopeId>> packParameterScopes(const SemDeclHeader& Header, ScopeId EffectiveScope, const frontend::ast::Param& ParamNode);
            bool computeFuncSignature(const SemDeclHeader& Header, const hir::MonomorphKey* InstanceKey = nullptr, ScopeId OverrideScope = {});

            SemaSession& Session;
            const SemaServices& Services;
            FfiValidator& Ffi;
            LayoutCalculator& Layouts;
    };

    class LayoutCalculator final
    {
        public:
            explicit LayoutCalculator(SemaSession& Session);

            // Pure compile-time declarations still require an acyclic by-value graph.
            bool validateLayout(hir::TypeId Type, core::SourceId TriggerSource, core::SourceRange TriggerSpan);
            const hir::TypeLayout* computeLayout(hir::TypeId Type, core::SourceId TriggerSource, core::SourceRange TriggerSpan);

        private:
            SemaSession& Session;
    };

    class FfiValidator final
    {
        public:
            explicit FfiValidator(SemaSession& Session);

            std::optional<FfiSafetyResult> queryFfiSafety(hir::TypeId Type, core::SourceId Source, core::SourceRange Span);
            core::Diagnostic buildUnsafeDiagnostic(const FfiSafetyResult& Result, hir::TypeId Type, hir::AbiKind Abi, core::SourceId Source, core::SourceRange Span) const;
            bool checkFfiSafety(hir::TypeId Type, hir::AbiKind Abi, bool IsReturnPosition, core::SourceId Source, core::SourceRange Span);
            bool isFfiSafe(hir::TypeId Type, hir::AbiKind Abi, bool IsReturnPosition, core::SourceId Source, core::SourceRange Span);
            bool checkFunctionConvention(const hir::SemFuncSig& Sig, core::SourceId Source, core::SourceRange Span);
            bool checkExternalFuncSignature(hir::DefId FuncDef, const hir::SemFuncSig& Sig, core::SourceId Source, core::SourceRange Span);
            bool checkExternalGlobalType(hir::TypeId Type, hir::AbiKind Abi, core::SourceId Source, core::SourceRange Span);
            std::optional<FfiSafetyResult> queryPositionSafety(hir::TypeId Type, hir::AbiKind Abi, bool IsReturnPosition, core::SourceId Source, core::SourceRange Span);

        private:
            std::optional<FfiSafetyResult> computeFfiSafety(hir::TypeId Type, core::SourceId Source, core::SourceRange Span);

            SemaSession& Session;
    };

    class OverloadCoexistenceChecker final
    {
        public:
            explicit OverloadCoexistenceChecker(SemaSession& Session);

            static bool parametersConflict(const SemSignatureDetail& Left, const SemSignatureDetail& Right, const hir::TypeTable& Types);
            bool checkModuleOverloads(ModuleId Module);
            bool checkScopeOverloads(ScopeId Scope);

        private:
            SemaSession& Session;
    };
} // namespace ink::sema

#endif
