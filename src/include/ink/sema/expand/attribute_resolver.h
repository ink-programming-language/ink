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
#include "ink/sema/session/sema_session.h"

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
    struct BuiltinImportAliases;
    struct ComptimeValue;
    using AttributeEvalCallback = std::function<std::optional<hir::ConstValId>(const frontend::ast::Expr*, hir::TypeId, ScopeId, core::SourceId)>;
    using AttributeTypeEvalCallback = std::function<hir::TypeId(const frontend::ast::Expr*, ScopeId)>;

    struct SemDeclHeader;
    enum class ScopeKind : std::uint8_t;
    bool addMetaTargetMask(std::uint64_t Ordinal, AttributeTargetMasks& OutMasks, bool AllowFuncBody = false) noexcept;
    std::uint64_t targetBitForDecl(const SemDeclHeader& Header, ScopeKind ContainerKind) noexcept;
    bool resolveMetaPathNames(SemaSession& Session, const frontend::ast::MetaPath& Path, ScopeId Scope, core::SourceId Source, const AttributeEvalCallback& Evaluate, std::vector<core::Name>& Names, bool Probe = false);
    std::optional<hir::DefId> resolveMetaDeclPath(SemaSession& Session, const frontend::ast::MetaPath& Path, ScopeId Scope, core::SourceId Source, const AttributeEvalCallback& Evaluate, SemDeclKind ExpectedKind, const BuiltinImportAliases* ProbeAliases = nullptr);

    struct PostSignatureFfiChecker
    {
            std::function<bool(hir::DefId, const hir::SemFuncSig&, core::SourceId, core::SourceRange)> CheckExternalFunc;
            std::function<bool(hir::TypeId, hir::AbiKind, bool, core::SourceId, core::SourceRange)> CheckFfiType;
    };

    struct CustomAttrHelperCallbacks
    {
            AttributeEvalCallback EvaluateArgument;
            std::function<bool(hir::TypeId, core::SourceId, core::SourceRange)> EnsureNominalAndLayout;
            std::function<hir::TypeId(const frontend::ast::TypeNode*, ScopeId)> ResolveParameterType;
            std::function<std::optional<std::pair<hir::TypeId, const hir::MonomorphKey*>>(hir::DefId, const frontend::ast::AttrItem&, ScopeId, core::SourceId, bool)> ResolveGenericAttrRecord;
            std::function<std::optional<hir::ConstValId>(const ComptimeValue&, hir::TypeId, core::SourceId, core::SourceRange)> MaterializeRuntimeTag;
            std::function<bool(hir::TypeId, core::SourceId, core::SourceRange)> CheckReadonlySharedTypeAdmissible;
    };

    class AttributeResolver final
    {
        public:
            AttributeResolver(SemaSession& Session, AttributeEvalCallback Evaluate, AttributeTypeEvalCallback EvaluateType);

            void setCustomAttrHelpers(CustomAttrHelperCallbacks Helpers);
            bool parseCustomAttributeDecl(hir::DefId AttrDeclDef, const frontend::ast::AttributeDecl& AstDecl, ScopeId Scope);

            bool hasBuiltinAttribute(ScopeId LookupScope, std::span<const frontend::ast::Attribute> RawAttrs, BuiltinAttrKind Kind, const BuiltinImportAliases& Aliases) const;

            std::span<const AppliedAttribute> evalDeclAttributes(InstantiatedDeclKey TargetDecl, ScopeId LookupScope, std::span<const frontend::ast::Attribute> RawAttrs, std::uint64_t TargetKindBit, AttributeScope Scope, bool AllowDeferDependent);
            std::span<const AppliedAttribute> evalSyntaxNodeAttributes(const SyntaxMountTarget& Target, ScopeId LookupScope, std::span<const frontend::ast::Attribute> RawAttrs, std::uint64_t TargetKindBit, AttributeScope Scope, bool AllowDeferDependent);
            std::span<const AppliedAttribute> evaluateDeferredAttributes(hir::DefId InstantiatedDecl, const hir::MonomorphKey* InstanceKey, std::span<const AppliedAttribute> TemplateAttrs, ScopeId LookupScope);

            // Compute effective allow lint mask from evaluated #[allow(...)] items while diagnosing unknown lints under outer mask.
            std::uint64_t collectAllowLintMask(std::span<const AppliedAttribute> Attrs) const;
            // Collect extension lint names and explicit `all` flag from evaluated #[allow(...)] items.
            ExtensionAllowState collectExtensionAllows(std::span<const AppliedAttribute> Attrs) const;
            // Record extension lint suppression rules (e.g. #[allow(all)] or #[allow(ext_rule)]) for a given site,
            // merging any active enclosing lexical extension allow scopes.
            void recordAllowScopes(ExtensionLintSite Site, std::span<const AppliedAttribute> Attrs) const;

        private:
            const AttributeDef* resolveAttribute(ScopeId LookupScope, const frontend::ast::AttrItem& Item, core::SourceId Source, const BuiltinImportAliases* ProbeAliases) const;
            bool evalBuiltinArgs(const AttributeDef& AttrDef, std::string_view AttrName, const frontend::ast::AttrItem& Item, ScopeId LookupScope, core::SourceId Source, std::vector<hir::ConstValId>& OutEvalArgs) const;
            bool evalCustomAttrArgs(const AttributeDef& AttrDef, std::string_view AttrName, const frontend::ast::AttrItem& Item, ScopeId LookupScope, core::SourceId Source, bool AllowDeferDependent, AppliedAttribute& InOutApplied) const;
            std::span<const AppliedAttribute> evalAttributeList(MountTarget Target, ScopeId LookupScope, std::span<const frontend::ast::Attribute> RawAttrs, std::uint64_t TargetKindBit, AttributeScope Scope, bool AllowDeferDependent);

            SemaSession& Session;
            AttributeEvalCallback Evaluate;
            AttributeTypeEvalCallback EvaluateType;
            CustomAttrHelperCallbacks CustomHelpers;
    };

    class BuiltinAttrDecoder final
    {
        public:
            explicit BuiltinAttrDecoder(SemaSession& Session);

            // The returned summary belongs to the session and is valid for the current query version.
            const DeclAttrSummary* decodePreSignatureForDecl(hir::DefId TargetDecl, const hir::MonomorphKey* InstanceKey, std::span<const AppliedAttribute> Attrs, const std::function<std::span<const AppliedAttribute>()>& Evaluate = {});
            bool decodeForFuncType(std::span<const AppliedAttribute> Attrs, bool IsFuncPtrSpelling, hir::AbiKind& OutAbi, bool& OutHasExplicitAbi, core::SourceId Source, core::SourceRange Span);
            bool decodeForLambda(std::span<const AppliedAttribute> Attrs, DeclAttrSummary& OutSummary, core::SourceId Source, core::SourceRange Span);
            bool validatePostSignatureContext(hir::DefId TargetDecl, const hir::MonomorphKey* InstanceKey, const DeclAttrSummary& Summary, const PostSignatureFfiChecker& Ffi) const;

        private:
            SemaSession& Session;
    };
} // namespace ink::sema

#endif
