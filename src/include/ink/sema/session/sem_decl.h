#ifndef INK_SEMA_SESSION_SEM_DECL_H
#define INK_SEMA_SESSION_SEM_DECL_H

#include "ink/core/name/name.h"
#include "ink/core/numeric/integer_bits.h"
#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/frontend/ast/ast_common.h"
#include "ink/frontend/ast/ast_decl.h"
#include "ink/frontend/ast/ast_expr.h"
#include "ink/frontend/ast/ast_quote.h"
#include "ink/frontend/ast/ast_type.h"
#include "ink/frontend/tokenizer/token.h"
#include "ink/hir/hir_module.h"
#include "ink/hir/types.h"
#include "ink/sema/session/sema_ids.h"
#include "ink/sema/session/sema_records.h"

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace ink::sema
{
    enum class SemDeclKind : std::uint8_t
    {
#define INK_SEMA_DECL_KIND(Kind, ...) Kind,
#include "ink/sema/session/sem_decl_kind.def"
#undef INK_SEMA_DECL_KIND
    };

    struct HirSourceOrigin
    {
            core::SourceId Source;
            core::SourceRange Span;
            ModuleId OriginModule;
            ModuleId KeywordOriginModule;
            HygieneId Hygiene;
            std::uint32_t PrePruneTokenOrdinal = frontend::tokenizer::Token::InvalidPrePruneOrdinal;
            std::optional<ExpansionPointKind> ExpansionKind;
            std::uint32_t OutputOrdinal = 0;
            std::optional<hir::HirOriginId> Parent;
    };

    struct DeclOrigin
    {
            core::SourceId Source;
            core::SourceRange Span;
            ModuleId KeywordOriginModule;
            std::uint32_t KeywordTokenOrdinal = frontend::tokenizer::Token::InvalidPrePruneOrdinal;
            std::span<const ExpansionPoint> ExpansionChain;
            ModuleId HostDefModule;
            hir::DefId HostDeclDef;
            const hir::MonomorphKey* HostInstanceKey = nullptr;
    };

    struct SemDeclHeader
    {
            hir::DefId Def;
            hir::DefId OwnerDef;
            ScopeId LexicalScope;
            std::uint64_t InheritedAllowLintMask = 0;
            SemDeclKind Kind = SemDeclKind::Function;
            core::Name Name = core::NAME_None;
            frontend::ast::VisibilityKind Visibility = frontend::ast::VisibilityKind::Default;
            bool IsStatic = false;
            bool IsComptime = false;
            bool IsAsync = false;
            bool IsGenerator = false;
            bool IsTemplate = false;
            bool IsOpaqueFfi = false;
            bool IsSynthesized = false;
            bool IsWrapOriginalImpl = false;
            // Failed evaluation can leave a partial or empty AppliedAttrs span.
            bool AttributeEvaluationFailed = false;
            static constexpr std::uint32_t InvalidStableDeclOrdinal = UINT32_MAX;
            std::uint32_t ExpandedOrder = 0;
            std::uint32_t StableDeclOrdinal = InvalidStableDeclOrdinal;
            std::span<const std::uint8_t> ImportedStableDeclKey;
            HygieneId Hygiene;
            HygieneId BodyHygiene;
            DeclOrigin Origin;
            std::span<const AppliedAttribute> AppliedAttrs;
            const DeclAttrSummary* DecodedAttrs = nullptr;
            const frontend::ast::Decl* AstDecl = nullptr;
            const frontend::ast::BlockStmt* ReplacedWrapBody = nullptr;
            const ExpandedSignatureSyntax* SignatureSyntax = nullptr;
            // This stable anchor is available to nested containers even before
            // this declaration receives its final order in its own container.
            ExpandedDeclPosition Position;
            std::span<const StaticValidationItem* const> TemplateValidations;

            bool requiresAttributeDecode() const noexcept
            {
                return AttributeEvaluationFailed || !AppliedAttrs.empty();
            }

            bool supportsComptimeCall(hir::AbiKind Abi, bool IsAsyncGeneratorNext) const noexcept
            {
                return Abi == hir::AbiKind::Ink && !IsAsync && !IsGenerator && !IsAsyncGeneratorNext && !(DecodedAttrs && DecodedAttrs->IsLinkImport);
            }

            bool isInitHook() const noexcept
            {
                return DecodedAttrs != nullptr && DecodedAttrs->IsInitHook;
            }
    };

    struct SemParamDetail
    {
            core::Name Name = core::NAME_None;
            hir::TypeId Type;
            bool IsAnonymous = false;
            bool IsForward = false;
            bool IsPack = false;
            const frontend::ast::TypeNode* TypeSyntax = nullptr;
            const frontend::ast::Expr* DefaultAst = nullptr;
            ScopeId DefinitionScope;
            const Phase1BindingTable* Phase1Bindings = nullptr;
            core::SourceRange Span;
    };

    struct SemSignatureDetail
    {
            hir::SemFuncSig CanonicalSig;
            std::vector<SemParamDetail> Params;
            bool HasReceiver = false;
            bool ReceiverIsMutRef = false;
            bool ReceiverIsConstRef = false;
            bool ReceiverIsByValue = false;
            const frontend::ast::TypeNode* ReturnTypeSyntax = nullptr;
            const ExpandedSignatureSyntax* Syntax = nullptr;
    };

    struct SemFunctionDetail
    {
            SemSignatureDetail Signature;
            bool HasBody = false;
            bool IsComptimeOnly = false;
            bool IsVirtual = false;
            bool IsOverride = false;
            bool IsFinal = false;
            bool IsAbstract = false;
            bool IsNoReturn = false;
            std::uint32_t WrapLayerDepth = 0;
            hir::SynthLifecycleTag SynthTag = hir::SynthLifecycleTag::None;
            hir::TypeId ExplicitInterfaceType;
            const frontend::ast::TypeNode* ExplicitInterfaceSyntax = nullptr;
            hir::DefId WrapOriginalImplDef;
    };

    struct SemVarDetail
    {
            hir::TypeId Type;
            frontend::ast::MutabilityKind Mutability = frontend::ast::MutabilityKind::Const;
            bool IsMutableAttr = false;
            bool HasInitializer = false;
            std::uint64_t ExplicitAlign = 0;
            std::uint32_t DirectFieldOrdinal = hir::HirGlobalVar::InvalidFieldOrdinal;
            const frontend::ast::TypeNode* TypeSyntax = nullptr;
            const frontend::ast::Expr* DefaultExprAst = nullptr;
            ScopeId DefinitionScope;
            const Phase1BindingTable* Phase1Bindings = nullptr;
    };

    struct SemTypeAliasDetail
    {
            hir::TypeId ResolvedTargetType;
            const frontend::ast::Expr* TargetExprSyntax = nullptr;
            ScopeId DefinitionScope;
            const Phase1BindingTable* Phase1Bindings = nullptr;
    };

    struct SemEnumVariantDetail
    {
            core::IntegerBits Discriminant;
            bool HasExplicitValue = false;
            const frontend::ast::Expr* DiscriminantExprAst = nullptr;
            hir::DefId PreviousVariant;
    };

    struct QuoteTemplateRecord
    {
            std::uint32_t TemplateId = 0;
            ModuleId OriginModule;
            core::SourceId Source;
            core::SourceRange Span;
            frontend::ast::CodeSlotKind SlotKind = frontend::ast::CodeSlotKind::Expr;
            HygieneId DefinitionHygiene;
            std::vector<frontend::ast::QuoteToken> Tokens;
    };
} // namespace ink::sema

#endif
