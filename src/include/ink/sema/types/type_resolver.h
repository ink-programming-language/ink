#ifndef INK_SEMA_TYPES_TYPE_RESOLVER_H
#define INK_SEMA_TYPES_TYPE_RESOLVER_H

#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/frontend/ast/ast_type.h"
#include "ink/hir/layout.h"
#include "ink/hir/types.h"
#include "ink/sema/session/sema_ids.h"

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace ink::sema
{
    class SemaSession;
    class AttributeResolver;
    class BuiltinAttrDecoder;
    class LayoutCalculator;
    class FfiValidator;
    struct DeclAttrSummary;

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

    struct InterfaceMethodIdentity
    {
            hir::TypeId DeclaringInterface;
            hir::DefId MethodDef;

            bool operator==(const InterfaceMethodIdentity& Other) const noexcept = default;
    };

    struct InterfaceSlotBinding
    {
            InterfaceMethodIdentity Requirement;
            hir::ResolvedMethodRef BoundImpl;
            bool IsExplicitImpl = false;
            bool IsAdoptedDefault = false;
            hir::TypeId DefaultOriginInterface;
            bool IsClassVirtualSlot = false;
            std::uint32_t ClassVTableSlot = 0xFFFF'FFFFU;
    };

    struct NominalHierarchyInfo
    {
            hir::TypeId OwnerType;
            hir::TypeId DirectBaseClass;
            std::vector<hir::TypeId> DirectInterfaces;
            std::vector<hir::TypeId> AllInterfaces;
            std::vector<hir::ResolvedMethodRef> VirtualIntroDecls;
            std::vector<hir::ResolvedMethodRef> MethodSlots;
            std::unordered_map<hir::TypeId, std::vector<InterfaceSlotBinding>> InterfaceBindings;
    };

    struct ValidatedExtend
    {
            hir::DefId ExtendDef;
            hir::TypeId ConcreteTargetType;
            bool IsGenericExtend = false;
            std::vector<std::uint8_t> StructuralTargetKey;
    };

    class TypeResolver final
    {
        public:
            TypeResolver(SemaSession& Session, AttributeResolver& AttrResolver, BuiltinAttrDecoder& AttrDecoder, FfiValidator& Ffi);

            hir::TypeId resolveTypeNode(const frontend::ast::TypeNode* Node, ScopeId Scope, HygieneId RefHygiene, TypePositionKind Position, const hir::MonomorphKey* ActiveSubst = nullptr, bool InsideComptimeContext = false);
            hir::TypeId resolveTypeExpr(const frontend::ast::Expr* Expr, ScopeId Scope, HygieneId RefHygiene, TypePositionKind Position, const hir::MonomorphKey* ActiveSubst = nullptr, bool InsideComptimeContext = false);
            hir::TypeId resolveTypeAlias(hir::DefId AliasDef, const hir::MonomorphKey* InstanceKey, core::SourceId UseSource, core::SourceRange UseSpan);
            bool resolveFuncSignature(hir::DefId FuncDef, LayoutCalculator& Layouts);
            bool resolveGlobalDeclType(hir::DefId GlobalDef, LayoutCalculator& Layouts);
            bool validateTypeForPosition(hir::TypeId Type, TypePositionKind Position, bool InsideComptimeContext, core::SourceId Source, core::SourceRange Span) const;

            hir::TypeFlags computeNominalTypeFlags(hir::TypeId NominalType);
            bool isPlainCopyableUnion(hir::TypeId UnionType) const noexcept;
            std::string formatTypeName(hir::TypeId Type) const;

        private:
            hir::TypeId resolveNamedType(const frontend::ast::NamedType& Node, ScopeId Scope, HygieneId RefHygiene, const hir::MonomorphKey* ActiveSubst, bool InsideComptimeContext);
            hir::TypeId resolveFuncType(const frontend::ast::FuncType& Node, ScopeId Scope, HygieneId RefHygiene, const hir::MonomorphKey* ActiveSubst);
            hir::TypeId resolveParenType(const frontend::ast::ParenType& Node, ScopeId Scope, HygieneId RefHygiene, const hir::MonomorphKey* ActiveSubst);

            SemaSession& Session;
            AttributeResolver& AttrResolver;
            BuiltinAttrDecoder& AttrDecoder;
            FfiValidator& Ffi;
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

            bool checkFfiSafety(hir::TypeId Type, hir::AbiKind Abi, bool IsReturnPosition, core::SourceId Source, core::SourceRange Span);
            bool isFfiSafe(hir::TypeId Type, hir::AbiKind Abi, bool IsReturnPosition, core::SourceId Source, core::SourceRange Span);
            bool checkExternalFuncSignature(hir::DefId FuncDef, const hir::SemFuncSig& Sig, core::SourceId Source, core::SourceRange Span);
            bool checkExternalSymbolName(std::string_view SymbolName, core::SourceId Source, core::SourceRange Span) const;
            bool validatePostSignatureContext(hir::DefId TargetDecl, const hir::MonomorphKey* InstanceKey, const DeclAttrSummary& Summary);

        private:
            bool checkFfiSafetyImpl(hir::TypeId Type, hir::AbiKind Abi, bool IsReturnPosition, core::SourceId Source, core::SourceRange Span, bool EmitDiag);

            SemaSession& Session;
    };

    class OverloadCoexistenceChecker final
    {
        public:
            explicit OverloadCoexistenceChecker(SemaSession& Session);

            bool checkModuleOverloads(ModuleId Module);
            bool checkNominalOverloads(hir::TypeId NominalType);

        private:
            SemaSession& Session;
    };
} // namespace ink::sema

#endif
