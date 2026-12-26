#ifndef INK_SEMA_TYPES_TYPE_RESOLVER_H
#define INK_SEMA_TYPES_TYPE_RESOLVER_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/frontend/ast/ast_type.h"
#include "ink/hir/layout.h"
#include "ink/hir/types.h"
#include "ink/sema/session/sema_ids.h"
#include "ink/sema/session/sema_records.h"

#include <cstdint>
#include <optional>
#include <string>

namespace ink::sema
{
    class SemaSession;
    class AttributeResolver;
    class BuiltinAttrDecoder;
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
            TypeResolver(SemaSession& Session, AttributeResolver& AttrResolver, BuiltinAttrDecoder& AttrDecoder, FfiValidator& Ffi, LayoutCalculator& Layouts);

            hir::TypeId resolveTypeNode(const frontend::ast::TypeNode* Node, ScopeId Scope, HygieneId RefHygiene, TypePositionKind Position, const hir::MonomorphKey* ActiveSubst = nullptr, bool InsideComptimeContext = false);
            hir::TypeId resolveTypeExpr(const frontend::ast::Expr* Expr, ScopeId Scope, HygieneId RefHygiene, TypePositionKind Position, const hir::MonomorphKey* ActiveSubst = nullptr, bool InsideComptimeContext = false);
            hir::TypeId resolveTypeAlias(hir::DefId AliasDef, const hir::MonomorphKey* InstanceKey, core::SourceId UseSource, core::SourceRange UseSpan);
            const DeclAttrSummary* readDeclarationAttributes(const SemDeclHeader& Header);
            bool resolveFuncSignature(hir::DefId FuncDef);
            bool resolveGlobalDeclType(hir::DefId GlobalDef);
            bool validateTypeForPosition(hir::TypeId Type, TypePositionKind Position, bool InsideComptimeContext, core::SourceId Source, core::SourceRange Span) const;

            std::string formatTypeName(hir::TypeId Type) const;

        private:
            struct Resolution;

            bool computeFuncSignature(const SemDeclHeader& Header);

            SemaSession& Session;
            AttributeResolver& AttrResolver;
            BuiltinAttrDecoder& AttrDecoder;
            FfiValidator& Ffi;
            LayoutCalculator& Layouts;
    };

    class LayoutCalculator final
    {
        public:
            explicit LayoutCalculator(SemaSession& Session);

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
            bool checkExternalFuncSignature(hir::DefId FuncDef, const hir::SemFuncSig& Sig, core::SourceId Source, core::SourceRange Span);

        private:
            std::optional<FfiSafetyResult> computeFfiSafety(hir::TypeId Type, core::SourceId Source, core::SourceRange Span);
            std::optional<FfiSafetyResult> queryPositionSafety(hir::TypeId Type, hir::AbiKind Abi, bool IsReturnPosition, core::SourceId Source, core::SourceRange Span);

            SemaSession& Session;
    };

    class OverloadCoexistenceChecker final
    {
        public:
            explicit OverloadCoexistenceChecker(SemaSession& Session);

            bool checkModuleOverloads(ModuleId Module);

        private:
            SemaSession& Session;
    };
} // namespace ink::sema

#endif
