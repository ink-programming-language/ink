#ifndef INK_SEMA_EXPAND_ATTRIBUTE_RESOLVER_H
#define INK_SEMA_EXPAND_ATTRIBUTE_RESOLVER_H

#include "ink/core/name/name.h"
#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/frontend/ast/ast_common.h"
#include "ink/frontend/ast/ast_decl.h"
#include "ink/hir/hir_module.h"
#include "ink/hir/types.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_ids.h"
#include "ink/sema/session/sema_records.h"

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <variant>
#include <vector>

namespace ink::sema
{
    class SemaSession;
    class FfiValidator;
    using AttributeEvalCallback = std::function<std::optional<hir::ConstValId>(const frontend::ast::Expr*, hir::TypeId, ScopeId, core::SourceId)>;

    struct AttributeDef
    {
            hir::DefId AttrDefId;
            BuiltinAttrKind BuiltinKind = BuiltinAttrKind::None;
            std::array<std::uint64_t, 3> TargetMaskByScope = {};
            bool IsRepeatable = false;
            bool RawIdentifierArgs = false;
            AttrRetentionKind Retention = AttrRetentionKind::Comptime;
            hir::DefId CompanionRecordStructDef;
            hir::TypeId MetaRecordType;
    };

    struct DecoratorDef
    {
            hir::DefId DecoratorDefId;
            std::array<std::uint64_t, 3> TargetMaskByScope = {};
    };

    struct TemplateSkeleton
    {
            hir::DefId TemplateDef;
            const frontend::ast::Decl* AstDecl = nullptr;
    };

    class InstanceOutputRegistry final
    {
        public:
            InstanceOutputRegistry() = default;
    };

    class AttributeResolver final
    {
        public:
            AttributeResolver(SemaSession& Session, AttributeEvalCallback Evaluate);

            std::span<const AppliedAttribute> evalDeclAttributes(InstantiatedDeclKey TargetDecl, ScopeId LookupScope, std::span<const frontend::ast::Attribute> RawAttrs, std::uint64_t TargetKindBit, std::uint8_t ScopeIndex, bool AllowDeferDependent);
            std::span<const AppliedAttribute> evalSyntaxNodeAttributes(const SyntaxMountTarget& Target, ScopeId LookupScope, std::span<const frontend::ast::Attribute> RawAttrs, std::uint64_t TargetKindBit, std::uint8_t ScopeIndex, bool AllowDeferDependent);

            // Compute effective allow lint mask from evaluated #[allow(...)] items while diagnosing unknown lints under outer mask.
            std::uint64_t collectAllowLintMask(std::span<const AppliedAttribute> Attrs) const;

        private:
            std::span<const AppliedAttribute> evalAttributeList(MountTarget Target, ScopeId LookupScope, std::span<const frontend::ast::Attribute> RawAttrs, std::uint64_t TargetKindBit, std::uint8_t ScopeIndex, bool AllowDeferDependent);

            SemaSession& Session;
            AttributeEvalCallback Evaluate;
    };

    class BuiltinAttrDecoder final
    {
        public:
            explicit BuiltinAttrDecoder(SemaSession& Session);

            bool decodePreSignatureForDecl(hir::DefId TargetDecl, const hir::MonomorphKey* InstanceKey, std::span<const AppliedAttribute> Attrs, DeclAttrSummary& OutSummary);
            bool validatePostSignatureContext(hir::DefId TargetDecl, const hir::MonomorphKey* InstanceKey, const DeclAttrSummary& Summary, FfiValidator& Ffi);
            bool decodeForFuncType(std::span<const AppliedAttribute> Attrs, bool IsFuncPtrSpelling, hir::AbiKind& OutAbi, bool& OutHasExplicitAbi, core::SourceId Source, core::SourceRange Span);
            bool decodeForLambda(std::span<const AppliedAttribute> Attrs, bool HasCaptures, bool IsComptimeLambda, DeclAttrSummary& OutSummary, core::SourceId Source, core::SourceRange Span);

        private:
            SemaSession& Session;
    };
} // namespace ink::sema

#endif
