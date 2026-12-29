#ifndef INK_LIB_INKMETA_WIRE_CODEC_H
#define INK_LIB_INKMETA_WIRE_CODEC_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/numeric/integer_bits.h"
#include "ink/frontend/ast/ast_common.h"
#include "ink/frontend/ast/ast_context.h"
#include "ink/frontend/ast/ast_decl.h"
#include "ink/frontend/ast/ast_expr.h"
#include "ink/frontend/ast/ast_quote.h"
#include "ink/frontend/ast/ast_stmt.h"
#include "ink/frontend/ast/ast_type.h"
#include "ink/hir/hir_arena.h"
#include "ink/hir/hir_builder.h"
#include "ink/hir/hir_expr.h"
#include "ink/hir/hir_module.h"
#include "ink/hir/hir_stmt.h"
#include "ink/hir/layout.h"
#include "ink/hir/target_abi.h"
#include "ink/hir/target_helpers.h"
#include "ink/hir/types.h"
#include "ink/inkmeta/build_types.h"
#include "ink/inkmeta/container_reader.h"
#include "ink/inkmeta/container_writer.h"
#include "ink/inkmeta/meta_format.h"
#include "ink/inkmeta/package_metadata_store.h"
#include "ink/sema/comptime/comptime_value.h"
#include "ink/sema/comptime/sandbox_file_reader.h"
#include "ink/sema/emission/reachability_collector.h"
#include "ink/sema/query/query_engine.h"
#include "ink/sema/resolve/module_graph.h"
#include "ink/sema/resolve/name_resolver.h"
#include "ink/sema/session/query_key.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/sema/session/sema_records.h"
#include "ink/sema/session/sema_session.h"
#include "ink/sema/session/well_known_items.h"
#include "ink/sema/types/type_key_encoder.h"

#include <array>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace ink::inkmeta::wire
{
    struct WireField;

    MetaError makeWireError(std::string_view ArtifactPath, std::string Message, MetaSectionKind Section, std::uint32_t RecordIndex, std::uint64_t Offset = 0ULL);
    const WireField* findField(std::span<const WireField> Fields, std::string_view Name) noexcept;

    struct WireOriginQualifiedRef
    {
            std::array<std::uint8_t, 16> OriginBuildUuid{};
            LocalRef Ref = LocalRef::null();
    };

    struct WireAtom
    {
            AtomTag Tag = AtomTag::Null;
            bool BoolVal = false;
            std::uint64_t UnsignedVal = 0ULL;
            std::int64_t SignedVal = 0LL;
            std::string EnumOrStringVal;
            LocalRef RefVal = LocalRef::null();
            std::uint32_t NodeOrdinalVal = 0U;
            WireEntityRef EntityVal;
            WireOriginQualifiedRef QualifiedVal;
            std::vector<std::uint8_t> RawBytesVal;
            std::vector<WireAtom> SequenceVal;
            std::vector<WireField> RecordVal;

            static WireAtom makeNull() noexcept;
            static WireAtom makeBool(bool Value) noexcept;
            static WireAtom makeUnsigned(std::uint64_t Value) noexcept;
            static WireAtom makeSigned(std::int64_t Value) noexcept;
            static WireAtom makeEnum(std::string Name);
            static WireAtom makeName(LocalRef StrRef) noexcept;
            static WireAtom makeBlob(LocalRef BlobRef) noexcept;
            static WireAtom makeTokenOrigin(LocalRef OriginRef) noexcept;
            static WireAtom makeNodeOrdinal(std::uint32_t Ordinal) noexcept;
            static WireAtom makeEntityRef(WireEntityRef Entity);
            static WireAtom makeCanonicalType(LocalRef TypeRef) noexcept;
            static WireAtom makeInstanceTypeRef(LocalRef InstRef) noexcept;
            static WireAtom makeValue(LocalRef ValRef) noexcept;
            static WireAtom makeQuoteTemplate(LocalRef QuoteRef) noexcept;
            static WireAtom makeFragmentRef(std::array<std::uint8_t, 16> BuildUuid, LocalRef FragRef) noexcept;
            static WireAtom makeHygieneContext(LocalRef HygieneRef) noexcept;
            static WireAtom makeSequence(std::vector<WireAtom> Items);
            static WireAtom makeRecord(std::vector<WireField> Fields);
            static WireAtom makeSubstitution(std::array<std::uint8_t, 16> BuildUuid, LocalRef SubRef) noexcept;
            static WireAtom makeSourceFile(LocalRef SourceFileRef) noexcept;
            static WireAtom makeRawContractBytes(std::vector<std::uint8_t> Bytes);
    };

    struct WireField
    {
            std::string Name;
            WireAtom Value;
    };

    struct WireNode
    {
            std::string KindName;
            LocalRef OriginRef = LocalRef::null();
            std::vector<WireField> Fields;
    };

    struct WireGenericArg
    {
            enum class Kind : std::uint8_t
            {
                SingleType,
                SingleValue,
                ArgPack,
            };

            Kind Tag = Kind::SingleType;
            LocalRef TypeRef = LocalRef::null();
            LocalRef ValueRef = LocalRef::null();
            std::vector<WireGenericArg> PackItems;
    };

    // Iterative explicit-work-stack wire encoding/decoding (no recursion on untrusted input).
    void writeWireEntityRef(RecordPayloadWriter& Out, const WireEntityRef& Entity, const std::function<LocalRef(std::string_view)>& InternStr, const std::function<LocalRef(std::span<const std::uint8_t>)>& InternBlob);
    std::expected<WireEntityRef, MetaError> readWireEntityRef(RecordPayloadReader& In, const InkMetaContainerReader& Container, std::string_view ArtifactPath, MetaSectionKind Section, std::uint32_t RecordIndex);

    void writeAtom(RecordPayloadWriter& Out, const WireAtom& Atom, const std::function<LocalRef(std::string_view)>& InternStr, const std::function<LocalRef(std::span<const std::uint8_t>)>& InternBlob);
    std::expected<WireAtom, MetaError> readAtom(RecordPayloadReader& In, const InkMetaContainerReader* Container, std::string_view ArtifactPath, MetaSectionKind Section, std::uint32_t RecordIndex, bool AllowRawContractBytes = false);
    std::expected<WireAtom, MetaError> readAtom(RecordPayloadReader& In, const InkMetaContainerReader& Container, std::string_view ArtifactPath, MetaSectionKind Section, std::uint32_t RecordIndex, bool AllowRawContractBytes = false);

    void writeSortedFields(RecordPayloadWriter& Out, std::vector<WireField> Fields, const std::function<LocalRef(std::string_view)>& InternStr, const std::function<LocalRef(std::span<const std::uint8_t>)>& InternBlob);
    std::expected<std::vector<WireField>, MetaError> readSortedFields(RecordPayloadReader& In, const InkMetaContainerReader* Container, std::string_view ArtifactPath, MetaSectionKind Section, std::uint32_t RecordIndex, bool AllowRawContractBytes = false);
    std::expected<std::vector<WireField>, MetaError> readSortedFields(RecordPayloadReader& In, const InkMetaContainerReader& Container, std::string_view ArtifactPath, MetaSectionKind Section, std::uint32_t RecordIndex, bool AllowRawContractBytes = false);

    void writeWireNode(RecordPayloadWriter& Out, const WireNode& Node, const std::function<LocalRef(std::string_view)>& InternStr, const std::function<LocalRef(std::span<const std::uint8_t>)>& InternBlob);
    std::expected<WireNode, MetaError> readWireNode(RecordPayloadReader& In, const InkMetaContainerReader& Container, std::string_view ArtifactPath, MetaSectionKind Section, std::uint32_t RecordIndex);

    void writeGenericArgRecord(RecordPayloadWriter& Out, const WireGenericArg& Arg);
    std::expected<WireGenericArg, MetaError> readGenericArgRecord(RecordPayloadReader& In, std::string_view ArtifactPath, MetaSectionKind Section, std::uint32_t RecordIndex);

    // Stable enum-name conversions covering all schema.md tag domains.
    std::string_view bootstrapModeName(sema::BootstrapMode Mode) noexcept;
    std::optional<sema::BootstrapMode> parseBootstrapMode(std::string_view Name) noexcept;

    std::string_view artifactKindName(CompanionArtifactKind Kind) noexcept;
    std::string_view nativeProviderKindWireName(target::NativeProviderKind Kind) noexcept;
    std::optional<target::NativeProviderKind> parseNativeProviderKindWire(std::string_view Name) noexcept;

    std::string_view moduleDepKindName(sema::ModuleDepKind Kind) noexcept;
    std::optional<sema::ModuleDepKind> parseModuleDepKind(std::string_view Name) noexcept;

    std::string_view scopeKindName(sema::ScopeKind Kind) noexcept;
    std::optional<sema::ScopeKind> parseScopeKind(std::string_view Name) noexcept;

    std::string_view semDeclKindName(sema::SemDeclKind Kind) noexcept;
    std::optional<sema::SemDeclKind> parseSemDeclKind(std::string_view Name) noexcept;

    std::string_view visibilityWireName(frontend::ast::VisibilityKind Kind) noexcept;
    std::optional<frontend::ast::VisibilityKind> parseVisibilityWire(std::string_view Name) noexcept;

    std::string_view semTypeKindName(hir::SemTypeKind Kind) noexcept;
    std::optional<hir::SemTypeKind> parseSemTypeKind(std::string_view Name) noexcept;

    std::vector<std::string_view> typeFlagsNames(hir::TypeFlags Flags);
    std::optional<hir::TypeFlags> parseTypeFlagName(std::string_view Name) noexcept;

    std::string_view abiKindWireName(hir::AbiKind Kind) noexcept;
    std::optional<hir::AbiKind> parseAbiKindWire(std::string_view Name) noexcept;

    std::string_view funcTypeSpellingName(frontend::ast::FuncTypeSpelling Spelling) noexcept;
    std::optional<frontend::ast::FuncTypeSpelling> parseFuncTypeSpelling(std::string_view Name) noexcept;

    std::string_view codeSlotKindWireName(frontend::ast::CodeSlotKind Kind) noexcept;
    std::optional<frontend::ast::CodeSlotKind> parseCodeSlotKindWire(std::string_view Name) noexcept;

    std::string_view synthLifecycleTagWireName(hir::SynthLifecycleTag Tag) noexcept;
    std::optional<hir::SynthLifecycleTag> parseSynthLifecycleTagWire(std::string_view Name) noexcept;

    std::string_view inlineHintWireName(hir::InlineHintKind Hint) noexcept;
    std::optional<hir::InlineHintKind> parseInlineHintWire(std::string_view Name) noexcept;

    std::string_view globalInitKindName(hir::GlobalInitKind Kind) noexcept;
    std::optional<hir::GlobalInitKind> parseGlobalInitKind(std::string_view Name) noexcept;

    std::string_view machineLinkageKindName(sema::MachineLinkageKind Kind) noexcept;
    std::optional<sema::MachineLinkageKind> parseMachineLinkageKind(std::string_view Name) noexcept;

    std::string_view builtinAttrKindName(sema::BuiltinAttrKind Kind) noexcept;
    std::optional<sema::BuiltinAttrKind> parseBuiltinAttrKind(std::string_view Name) noexcept;

    std::string_view attrRetentionKindName(sema::AttrRetentionKind Kind) noexcept;
    std::optional<sema::AttrRetentionKind> parseAttrRetentionKind(std::string_view Name) noexcept;

    std::string_view decoratorRoleKindName(sema::DecoratorRoleKind Kind) noexcept;
    std::optional<sema::DecoratorRoleKind> parseDecoratorRoleKind(std::string_view Name) noexcept;

    std::string_view wellKnownItemKindName(sema::WellKnownItemKind Kind) noexcept;
    std::optional<sema::WellKnownItemKind> parseWellKnownItemKind(std::string_view Name) noexcept;

    std::string_view expansionPointKindName(sema::ExpansionPointKind Kind) noexcept;
    std::optional<sema::ExpansionPointKind> parseExpansionPointKind(std::string_view Name) noexcept;

    std::string_view specialFragmentKindName(sema::SpecialFragmentKind Kind) noexcept;
    std::optional<sema::SpecialFragmentKind> parseSpecialFragmentKind(std::string_view Name) noexcept;

    std::string_view queryKindName(sema::QueryKind Kind) noexcept;
    std::optional<sema::QueryKind> parseQueryKind(std::string_view Name) noexcept;

    std::string_view lookupProbeKindName(sema::LookupProbeKind Kind) noexcept;
    std::optional<sema::LookupProbeKind> parseLookupProbeKind(std::string_view Name) noexcept;

    std::string_view protocolOpKindName(sema::ProtocolOpKind Kind) noexcept;
    std::optional<sema::ProtocolOpKind> parseProtocolOpKind(std::string_view Name) noexcept;

    std::string_view lintOverrideLevelName(core::LintOverrideLevel Level) noexcept;
    std::optional<core::LintOverrideLevel> parseLintOverrideLevel(std::string_view Name) noexcept;

    std::string_view debugInfoLevelName(codegen::DebugInfoLevel Level) noexcept;
    std::optional<codegen::DebugInfoLevel> parseDebugInfoLevel(std::string_view Name) noexcept;

    std::string_view optLevelName(codegen::CodeGenOptLevel Level) noexcept;
    std::string_view relocModelName(codegen::RelocModelKind Kind, const target::TargetContext& Target) noexcept;
    std::string_view codeModelName(codegen::CodeModelKind Kind) noexcept;

    std::string_view staticExitGroupName(core::ProgramStaticExitDesc::Group Group) noexcept;
    std::optional<core::ProgramStaticExitDesc::Group> parseStaticExitGroup(std::string_view Name) noexcept;

    std::string_view fileReadKindName(sema::FileReadKind Kind) noexcept;
    std::optional<sema::FileReadKind> parseFileReadKind(std::string_view Name) noexcept;

    std::string_view loweredParamRoleName(hir::LoweredParamRole Role) noexcept;
    std::optional<hir::LoweredParamRole> parseLoweredParamRole(std::string_view Name) noexcept;

    std::string_view loweredReturnRoleName(hir::LoweredReturnRole Role) noexcept;
    std::optional<hir::LoweredReturnRole> parseLoweredReturnRole(std::string_view Name) noexcept;

    std::string_view physicalTypeKindName(hir::PhysicalType::Kind Form) noexcept;
    std::optional<hir::PhysicalType::Kind> parsePhysicalTypeKind(std::string_view Name) noexcept;

    std::string_view diagnosticRelatedKindName(core::DiagnosticRelatedKind Kind) noexcept;
    std::optional<core::DiagnosticRelatedKind> parseDiagnosticRelatedKind(std::string_view Name) noexcept;

    std::optional<core::DiagnosticArgumentName> parseDiagnosticArgumentName(std::string_view Name) noexcept;

    // Physical contract [Field] encoding (function and data).
    std::vector<std::uint8_t> encodeFunctionPhysicalContractBytes(const hir::PhysicalFuncAbi& Abi, const hir::TypeTable& Types, const hir::LayoutTable& Layouts, const sema::TypeKeyEncoder* KeyEncoder);
    std::vector<std::uint8_t> encodeDataPhysicalContractBytes(std::span<const std::uint8_t> TypeKey, const hir::TypeLayout* Layout, bool IsReadonly, const sema::TypeKeyEncoder* KeyEncoder = nullptr);
    std::expected<void, MetaError> validatePhysicalContractBytes(std::span<const std::uint8_t> Bytes, bool IsFunction, std::string_view ArtifactPath);
    bool helperMatchesFunctionPhysicalContract(const target::TargetContext& Target, const hir::TargetHelperEntry& Helper, std::span<const std::uint8_t> FunctionContractBytes);

    // AST flat node serialization/deserialization callbacks.
    struct AstEncodeCallbacks
    {
            std::function<LocalRef(std::string_view)> InternString;
            std::function<LocalRef(std::span<const std::uint8_t>)> InternBlob;
            std::function<LocalRef(core::SourceId, core::SourceRange, std::uint32_t)> InternTokenOrigin;
            std::function<std::optional<WireOriginQualifiedRef>(const frontend::ast::QuoteSubstitution&)> ResolveSubstitution;
    };

    struct AstDecodeCallbacks
    {
            const InkMetaContainerReader* Container = nullptr;
            std::string_view ArtifactPath;
            MetaSectionKind Section = MetaSectionKind::Bodies;
            std::uint32_t RecordIndex = 0U;
            std::function<std::expected<std::string, MetaError>(LocalRef)> ReadString;
            std::function<std::expected<std::vector<std::uint8_t>, MetaError>(LocalRef)> ReadBlob;
            std::function<std::expected<frontend::ast::TokenOrigin, MetaError>(LocalRef)> DecodeTokenOrigin;
            std::function<std::expected<frontend::ast::QuoteSubstitution, MetaError>(std::span<const std::uint8_t, 16>, LocalRef, bool)> DecodeSubstitution;
    };

    struct EncodedAstTable
    {
            std::vector<WireNode> Nodes;
            std::unordered_map<const void*, std::uint32_t> PointerToOrdinal;
    };

    std::expected<std::uint32_t, MetaError> encodeAstDecl(const frontend::ast::Decl* Node, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb);
    std::expected<std::uint32_t, MetaError> encodeAstStmt(const frontend::ast::Stmt* Node, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb);
    std::expected<std::uint32_t, MetaError> encodeAstExpr(const frontend::ast::Expr* Node, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb);
    std::expected<std::uint32_t, MetaError> encodeAstType(const frontend::ast::TypeNode* Node, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb);
    std::expected<std::uint32_t, MetaError> encodeAstAttrItem(const frontend::ast::AttrItem& Item, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb);
    std::expected<std::uint32_t, MetaError> encodeAstBaseItem(const frontend::ast::BaseItem& Item, core::SourceId Source, EncodedAstTable& Table, const AstEncodeCallbacks& Cb);

    struct DecodedAstTable
    {
            std::vector<const frontend::ast::Decl*> Decls;
            std::vector<const frontend::ast::Stmt*> Stmts;
            std::vector<const frontend::ast::Expr*> Exprs;
            std::vector<const frontend::ast::TypeNode*> Types;
            std::vector<const frontend::ast::AttrItem*> AttrItems;
            std::vector<const frontend::ast::BaseItem*> BaseItems;
            std::vector<std::string> Kinds;
    };

    std::expected<DecodedAstTable, MetaError> decodeAstNodeTable(std::span<const WireNode> Nodes, frontend::ast::ASTContext& AstCtx, const AstDecodeCallbacks& Cb);

    // HIR flat node serialization/deserialization callbacks.
    struct HirEncodeCallbacks
    {
            std::function<LocalRef(std::string_view)> InternString;
            std::function<LocalRef(std::span<const std::uint8_t>)> InternBlob;
            std::function<LocalRef(core::SourceId, core::SourceRange, hir::HirOriginId)> InternHirOrigin;
            std::function<WireEntityRef(hir::DefId)> EncodeEntity;
            std::function<LocalRef(hir::TypeId)> EncodeType;
            std::function<LocalRef(const hir::MonomorphKey*)> EncodeInstance;
            std::function<LocalRef(hir::ConstValId)> EncodeConstVal;
            std::function<LocalRef(std::uint32_t)> EncodeQuoteTemplate;
            std::function<std::string(std::uint32_t)> ModulePathOf;
    };

    struct HirDecodeCallbacks
    {
            sema::SemaSession* Session = nullptr;
            const InkMetaContainerReader* Container = nullptr;
            std::string_view ArtifactPath;
            MetaSectionKind Section = MetaSectionKind::Bodies;
            std::uint32_t RecordIndex = 0U;
            std::function<std::expected<std::string, MetaError>(LocalRef)> ReadString;
            std::function<std::expected<std::tuple<core::SourceId, core::SourceRange, hir::HirOriginId>, MetaError>(LocalRef)> DecodeHirOrigin;
            std::function<std::expected<hir::DefId, MetaError>(const WireEntityRef&)> DecodeEntity;
            std::function<std::expected<hir::TypeId, MetaError>(LocalRef)> DecodeType;
            std::function<std::expected<const hir::MonomorphKey*, MetaError>(LocalRef)> DecodeInstance;
            std::function<std::expected<hir::ConstValId, MetaError>(LocalRef)> DecodeConstVal;
            std::function<std::expected<std::uint32_t, MetaError>(LocalRef)> DecodeQuoteTemplate;
            std::function<std::expected<std::uint32_t, MetaError>(std::string_view)> ResolveModuleIndex;
    };

    std::expected<void, MetaError> encodeHirEvalBody(const hir::HirFuncBody& Body, RecordPayloadWriter& Out, const HirEncodeCallbacks& Cb, bool AllowCoroutineNodes = false);
    std::expected<const hir::HirFuncBody*, MetaError> decodeHirEvalBody(RecordPayloadReader& In, const sema::BodyLookupKey& ExpectedKey, const HirDecodeCallbacks& Cb);

    // Deterministic canonical ODR summary projection for a concrete HIR function (including coroutine plans).
    std::vector<std::uint8_t> projectHirBodyForOdr(const hir::HirFuncBody& Body, const sema::SemaSession& Session, const sema::TypeKeyEncoder& KeyEncoder);
} // namespace ink::inkmeta::wire

#endif
