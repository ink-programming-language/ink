#ifndef INK_LIB_INKMETA_AST_CODEC_INTERNAL_H
#define INK_LIB_INKMETA_AST_CODEC_INTERNAL_H

#include "wire_codec.h"

#include "ink/core/name/name_pool.h"
#include "ink/core/support/macro_utils.h"

#include <algorithm>
#include <limits>
#include <unordered_map>

namespace ink::inkmeta::wire::ast_detail
{
    MetaError makeAstError(const AstDecodeCallbacks& Cb, std::string Message);
    std::string_view numericBaseName(core::NumericBase Base) noexcept;
    std::optional<core::NumericBase> parseNumericBase(std::string_view Name) noexcept;
    std::string_view stringModeName(frontend::tokenizer::StringMode Mode) noexcept;
    std::optional<frontend::tokenizer::StringMode> parseStringMode(std::string_view Name) noexcept;
    std::string_view tokenKindWireName(frontend::tokenizer::TokenKind Kind) noexcept;
    std::optional<frontend::tokenizer::TokenKind> parseTokenKindWire(std::string_view Name) noexcept;
    std::string_view unaryOpWireName(frontend::ast::UnaryOpKind Op) noexcept;
    std::optional<frontend::ast::UnaryOpKind> parseUnaryOpWire(std::string_view Name) noexcept;
    std::string_view binaryOpWireName(frontend::ast::BinaryOpKind Op) noexcept;
    std::optional<frontend::ast::BinaryOpKind> parseBinaryOpWire(std::string_view Name) noexcept;
    std::string_view assignOpWireName(frontend::ast::AssignOpKind Op) noexcept;
    std::optional<frontend::ast::AssignOpKind> parseAssignOpWire(std::string_view Name) noexcept;
    std::string_view memberAccessWireName(frontend::ast::MemberAccessKind Kind) noexcept;
    std::optional<frontend::ast::MemberAccessKind> parseMemberAccessWire(std::string_view Name) noexcept;
    std::string_view declSlotWireName(frontend::ast::DeclSlotKind Kind) noexcept;
    std::optional<frontend::ast::DeclSlotKind> parseDeclSlotWire(std::string_view Name) noexcept;
    std::string_view mutabilityWireName(frontend::ast::MutabilityKind Kind) noexcept;
    std::optional<frontend::ast::MutabilityKind> parseMutabilityWire(std::string_view Name) noexcept;
    std::string_view refModifierWireName(frontend::ast::RefModifierKind Kind) noexcept;
    std::optional<frontend::ast::RefModifierKind> parseRefModifierWire(std::string_view Name) noexcept;
    std::string_view forInModeWireName(frontend::ast::ForInBindingMode Mode) noexcept;
    std::optional<frontend::ast::ForInBindingMode> parseForInModeWire(std::string_view Name) noexcept;
    std::string_view compositeTypeWireName(frontend::ast::CompositeTypeKind Kind) noexcept;
    std::optional<frontend::ast::CompositeTypeKind> parseCompositeTypeWire(std::string_view Name) noexcept;
    std::string_view quoteDelimWireName(frontend::ast::QuoteDelimiterKind Kind) noexcept;
    std::optional<frontend::ast::QuoteDelimiterKind> parseQuoteDelimWire(std::string_view Name) noexcept;
    WireAtom makeTokenOriginAtom(const frontend::ast::TokenOrigin& Orig, core::SourceId DefaultSource, const AstEncodeCallbacks& Cb);
    WireAtom makeSpanOriginAtom(core::SourceId Source, core::SourceRange Span, std::uint32_t Ordinal, const AstEncodeCallbacks& Cb);
    WireAtom makeNameAtom(core::Name Name, const AstEncodeCallbacks& Cb);
    WireAtom makeBlobFromString(std::string_view Text, const AstEncodeCallbacks& Cb);
    WireAtom makeSubstitutionAtom(const frontend::ast::QuoteSubstitution& Sub, const AstEncodeCallbacks& Cb);
    std::expected<WireAtom, MetaError> encodeDeclNameAtom(const frontend::ast::DeclName& Name, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb);
    std::expected<WireAtom, MetaError> encodeBindingNameAtom(const frontend::ast::BindingName& Name, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb);
    std::expected<WireAtom, MetaError> encodeArgumentAtom(const frontend::ast::Argument& Arg, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb);
    std::expected<WireAtom, MetaError> encodeMetaPathAtom(const frontend::ast::MetaPath& Path, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb);
    std::expected<WireAtom, MetaError> encodeAttrItemRecord(const frontend::ast::AttrItem& Item, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb);
    std::expected<WireAtom, MetaError> encodeAttributesSeq(std::span<const frontend::ast::Attribute> Attrs, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb);
    std::expected<WireAtom, MetaError> encodeDecoratorsSeq(std::span<const frontend::ast::Decorator> Decos, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb);
    std::expected<WireAtom, MetaError> encodeSpliceItemAtom(const frontend::ast::SpliceItem& Item, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb);
    std::expected<WireAtom, MetaError> encodeParamListRecord(const frontend::ast::ParamList& List, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb);
    std::expected<WireAtom, MetaError> encodeModifiersAtom(const frontend::ast::DeclModifiers* Mods, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb);
    std::expected<WireAtom, MetaError> encodeBindingTargetAtom(const frontend::ast::BindingTarget* Target, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb);
    std::expected<WireAtom, MetaError> encodeStmtInitAtom(const frontend::ast::StmtInit& Init, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb);
    std::expected<WireAtom, MetaError> encodeInitExprHeaderAtom(const frontend::ast::InitExprHeader& Header, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb);
    std::expected<WireAtom, MetaError> encodeForHeaderAtom(const frontend::ast::ForHeader& Header, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb);
    std::expected<WireAtom, MetaError> encodeBaseTypeRecord(const frontend::ast::BaseType& Base, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb);
    std::expected<WireAtom, MetaError> encodeComptimeBaseBranchAtom(const frontend::ast::ComptimeBaseBranch& Branch, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb);
    std::expected<WireAtom, MetaError> encodeBaseItemRecord(const frontend::ast::BaseItem& Item, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb);
    std::expected<WireAtom, MetaError> encodeTypeSegmentSuffixSeq(std::span<const frontend::ast::TypeSegmentSuffix> Suffixes, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb);
    std::expected<WireAtom, MetaError> encodeTypeSegmentsSeq(std::span<const frontend::ast::TypeSegment> Segments, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb);
    std::expected<WireAtom, MetaError> encodeQuoteTokenAtom(const frontend::ast::QuoteToken& Tok, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb);
    std::expected<WireAtom, MetaError> encodeDeclSpliceBranchAtom(const frontend::ast::DeclSpliceBranch& Branch, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb);
    std::expected<WireAtom, MetaError> encodeComptimeStmtBranchAtom(const frontend::ast::ComptimeStmtBranch& Branch, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb);

    struct AstDecoderContext
    {
            frontend::ast::ASTContext& AstCtx;
            const AstDecodeCallbacks& Cb;
            DecodedAstTable& Out;
            std::uint32_t CurrentIdx = 0U;

            std::expected<frontend::ast::TokenOrigin, MetaError> decOrigin(const WireAtom& A, bool Optional) const;
            std::expected<core::SourceRange, MetaError> decSpan(const WireAtom& A) const;
            std::expected<core::Name, MetaError> decName(const WireAtom& A) const;
            std::expected<std::string_view, MetaError> decBlobStr(const WireAtom& A) const;
            std::expected<const frontend::ast::Expr*, MetaError> getExpr(const WireAtom& A, bool Optional) const;
            std::expected<const frontend::ast::Stmt*, MetaError> getStmt(const WireAtom& A, bool Optional) const;
            std::expected<const frontend::ast::BlockStmt*, MetaError> getBlock(const WireAtom& A, bool Optional) const;
            std::expected<const frontend::ast::Decl*, MetaError> getDecl(const WireAtom& A, bool Optional) const;
            std::expected<const frontend::ast::TypeNode*, MetaError> getType(const WireAtom& A, bool Optional) const;
            std::uint32_t optOrdinal(const WireAtom& A) const noexcept;
            std::expected<frontend::ast::QuoteSubstitution, MetaError> decSub(const WireAtom& A, bool IsDynamicIdent) const;
            std::expected<frontend::ast::DeclName, MetaError> decDeclName(const WireAtom& A) const;
            std::expected<frontend::ast::BindingName, MetaError> decBindingName(const WireAtom& A) const;
            std::expected<frontend::ast::Argument, MetaError> decArg(const WireAtom& A) const;
            std::expected<frontend::ast::MetaPath, MetaError> decMetaPath(const WireAtom& A) const;
            std::expected<frontend::ast::AttrItem, MetaError> decAttrItemFields(std::span<const WireField> F, core::SourceRange FallbackSpan) const;
            std::expected<std::span<const frontend::ast::Attribute>, MetaError> decAttrs(const WireAtom& A) const;
            std::expected<std::span<const frontend::ast::Decorator>, MetaError> decDecos(const WireAtom& A) const;
            std::expected<frontend::ast::SpliceItem, MetaError> decSpliceItem(const WireAtom& A) const;
            std::expected<frontend::ast::ParamList, MetaError> decParamList(const WireAtom& A) const;
            std::expected<const frontend::ast::DeclModifiers*, MetaError> decModifiers(const WireAtom& A) const;
            std::expected<const frontend::ast::BindingTarget*, MetaError> decBindingTarget(const WireAtom& A) const;
            std::expected<frontend::ast::StmtInit, MetaError> decStmtInit(const WireAtom& A) const;
            std::expected<frontend::ast::InitExprHeader, MetaError> decInitExprHeader(const WireAtom& A) const;
            std::expected<frontend::ast::ForHeader, MetaError> decForHeader(const WireAtom& A) const;
            std::expected<frontend::ast::BaseType, MetaError> decBaseType(const WireAtom& A) const;
            std::expected<frontend::ast::ComptimeBaseBranch, MetaError> decComptimeBaseBranch(const WireAtom& A) const;
            std::expected<frontend::ast::BaseItem, MetaError> decBaseItemFields(std::span<const WireField> F, core::SourceRange FallbackSpan) const;
            std::expected<frontend::ast::BaseItem, MetaError> decBaseItem(const WireAtom& A) const;
            std::expected<std::span<const frontend::ast::TypeSegmentSuffix>, MetaError> decSuffixes(const WireAtom& A) const;
            std::expected<std::span<const frontend::ast::TypeSegment>, MetaError> decTypeSegments(const WireAtom& A) const;
            std::expected<frontend::ast::QuoteToken, MetaError> decQuoteToken(const WireAtom& A) const;
            std::expected<frontend::ast::DeclSpliceBranch, MetaError> decDeclSpliceBranch(const WireAtom& A) const;
            std::expected<frontend::ast::ComptimeStmtBranch, MetaError> decComptimeStmtBranch(const WireAtom& A) const;
    };

    std::expected<bool, MetaError> decodeAstTypeNode(AstDecoderContext& Ctx, std::string_view K, std::span<const WireField> F, core::SourceRange Span);
    std::expected<bool, MetaError> decodeAstExprNode(AstDecoderContext& Ctx, std::string_view K, std::span<const WireField> F, core::SourceRange Span);
    std::expected<bool, MetaError> decodeAstStmtNode(AstDecoderContext& Ctx, std::string_view K, std::span<const WireField> F, core::SourceRange Span);
    std::expected<bool, MetaError> decodeAstDeclNode(AstDecoderContext& Ctx, std::string_view K, std::span<const WireField> F, core::SourceRange Span);
} // namespace ink::inkmeta::wire::ast_detail

#endif
