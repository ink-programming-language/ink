#ifndef INK_TOOLCHAIN_IDE_IDE_TYPES_H
#define INK_TOOLCHAIN_IDE_IDE_TYPES_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/core/source/text_edit.h"
#include "ink/core/support/cancellation.h"
#include "ink/sema/check/overload_resolver.h"
#include "ink/sema/comptime/sandbox_file_reader.h"
#include "ink/sema/session/sem_decl.h"
#include "ink/toolchain/ide/vfs.h"
#include "ink/toolchain/workspace/workspace_graph.h"

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace ink::toolchain::ide
{
    using core::CancellationToken;

    struct ResourceObservation
    {
            sema::ExternalFileDepEntry Dependency;
            bool OverlayDiffers = false;
            std::uint64_t Revision = 0;
    };

    struct FilePosition
    {
            std::string CanonicalPath;
            std::uint32_t ByteOffset = 0;
    };

    struct SignaturePreview
    {
            std::string DocumentKey;
            std::string Utf8Text;
            core::SourceRange NameSpan;
    };

    struct FileLocation
    {
            std::string CanonicalPath;
            core::SourceRange Span;
            bool IsFromMetadataWithoutSource = false;
            std::optional<SignaturePreview> Preview;
    };

    struct HoverResult
    {
            std::string SignatureText;
            std::optional<std::string> DocumentationMarkdown;
            std::optional<std::uint64_t> TypeByteSize;
            std::optional<std::uint64_t> TypeByteAlign;
            std::optional<std::uint64_t> FieldByteOffset;
            std::optional<bool> IsFfiSafe;
            std::optional<std::string> ComptimeValuePreview;
            core::SourceRange HighlightSpan;
    };

    struct CompletionCandidate
    {
            enum class Kind : std::uint8_t
            {
                Module,
                Type,
                Interface,
                EnumVariant,
                Function,
                Method,
                Field,
                Variable,
                Attribute,
                Decorator,
                Keyword,
            };

            Kind ItemKind = Kind::Variable;
            std::string Label;
            std::string Detail;
            std::string InsertText;
            bool IsFromExtend = false;
            bool IsComptimeOnly = false;
            bool IsDeprecated = false;
            bool IsMemberCompletion = false;
    };

    struct SignatureCandidate
    {
            std::string Label;
            std::vector<std::string> ParameterLabels;
            std::vector<sema::CallArgumentBinding> Bindings;
            std::optional<std::uint32_t> ActiveParameter;
    };

    struct SignatureHelpResult
    {
            std::vector<SignatureCandidate> Signatures;
            std::optional<std::uint32_t> ActiveSignature;
    };

    struct InlayHintItem
    {
            enum class Kind : std::uint8_t
            {
                InferredType,
                ParameterName,
                ImplicitMove,
                ComptimeEvaluated,
            };

            Kind HintKind = Kind::InferredType;
            std::uint32_t ByteOffset = 0;
            std::string Label;
    };

    enum class SemanticTokenType : std::uint16_t
    {
        Namespace = 0,
        Type = 1,
        Class = 2,
        Enum = 3,
        Interface = 4,
        Struct = 5,
        TypeParameter = 6,
        Parameter = 7,
        Variable = 8,
        Property = 9,
        EnumMember = 10,
        Function = 11,
        Method = 12,
        Macro = 13,
        Keyword = 14,
        Comment = 15,
        String = 16,
        Number = 17,
        Operator = 18,
    };

    inline constexpr std::string_view SemanticTokenTypeNames[] = {
        "namespace",
        "type",
        "class",
        "enum",
        "interface",
        "struct",
        "typeParameter",
        "parameter",
        "variable",
        "property",
        "enumMember",
        "function",
        "method",
        "macro",
        "keyword",
        "comment",
        "string",
        "number",
        "operator",
    };

    enum class SemanticTokenModifier : std::uint16_t
    {
        None = 0,
        Declaration = 1U << 0U,
        Readonly = 1U << 1U,
        Static = 1U << 2U,
        Deprecated = 1U << 3U,
        DefaultLibrary = 1U << 4U,
    };

    inline constexpr std::string_view SemanticTokenModifierNames[] = {
        "declaration",
        "readonly",
        "static",
        "deprecated",
        "defaultLibrary",
    };

    struct SemanticTokenSpan
    {
            core::SourceRange Span;
            std::uint16_t TokenType = 0;
            std::uint16_t TokenModifiers = 0;
    };

    struct ExpansionFrame
    {
            std::string Kind;
            std::optional<std::uint32_t> Parent;
            std::optional<std::uint32_t> OutputOrdinal;
            std::optional<FileLocation> UseSite;
            std::optional<FileLocation> DefinitionSite;
            std::string HygieneModule;
            bool IsCallSite = false;
    };

    struct ExpansionMapping
    {
            core::SourceRange GeneratedSpan;
            std::uint32_t FrameIndex = 0;
    };

    struct MetaExpansionView
    {
            std::string ExpandedInkSource;
            std::vector<std::string> AppliedDecorators;
            FileLocation Origin;
            std::vector<ExpansionFrame> Frames;
            std::vector<ExpansionMapping> Mappings;
    };

    struct LayoutInspectionView
    {
            std::string TypeName;
            std::uint64_t ByteSize = 0;
            std::uint64_t ByteAlign = 0;
            std::uint64_t RequiredAlign = 0;
            bool IsPacked = false;
            bool IsReprC = false;
            bool IsFfiSafe = false;
            struct FieldView
            {
                    std::string Name;
                    std::string TypeName;
                    std::uint64_t ByteOffset = 0;
                    std::uint64_t ByteSize = 0;
                    std::uint64_t EffectiveAlign = 0;
            };
            std::vector<FieldView> Fields;
    };

    struct WorkspaceEdit
    {
            std::unordered_map<std::string, std::vector<core::TextEdit>> FileEdits;
            std::unordered_map<std::string, DocumentSnapshot> OriginalDocuments;
    };

    struct CodeAction
    {
            std::string Title;
            std::optional<std::uint32_t> DiagnosticIndex;
            bool MachineApplicable = false;
            WorkspaceEdit Edit;
    };

    enum class QueryCancelStatus : std::uint8_t
    {
        Cancelled,
    };

    struct TestAnalysisTarget
    {
            workspace::TestGraphKind Kind = workspace::TestGraphKind::Unit;
            std::string OwnerPackageName;
            std::string CaseName;
    };

    enum class SymbolKind : std::uint8_t
    {
        Module = 2,
        Class = 5,
        Method = 6,
        Property = 7,
        Field = 8,
        Constructor = 9,
        Enum = 10,
        Interface = 11,
        Function = 12,
        Variable = 13,
        Constant = 14,
        EnumMember = 22,
        Struct = 23,
        TypeParameter = 26,
    };

    struct DocumentSymbolItem
    {
            std::string Name;
            std::string Detail;
            SymbolKind Kind = SymbolKind::Variable;
            bool IsDeprecated = false;
            core::SourceRange Range;
            core::SourceRange SelectionRange;
            std::vector<DocumentSymbolItem> Children;
    };

    struct WorkspaceSymbolItem
    {
            std::string Name;
            SymbolKind Kind = SymbolKind::Variable;
            bool IsDeprecated = false;
            std::string ContainerName;
            FileLocation Location;
    };

    struct FoldingRangeItem
    {
            enum class Kind : std::uint8_t
            {
                Region,
                Comment,
                Imports,
            };

            Kind RangeKind = Kind::Region;
            core::SourceRange Span;
    };

    struct DocumentHighlightItem
    {
            enum class Kind : std::uint8_t
            {
                Text = 1,
                Read = 2,
                Write = 3,
            };

            core::SourceRange Span;
            Kind HighlightKind = Kind::Read;
    };

    struct SelectionRangeChain
    {
            // Ordered strictly innermost to outermost.
            std::vector<core::SourceRange> Ranges;
    };

    struct HierarchySymbolItem
    {
            std::string Name;
            SymbolKind Kind = SymbolKind::Function;
            bool IsDeprecated = false;
            std::string Detail;
            FileLocation Location;
            core::SourceRange SelectionSpan;
            std::string ModulePath;
            std::uint32_t ExpandedOrder = 0;
            sema::SemDeclKind DeclKind = sema::SemDeclKind::Function;
    };

    struct CallHierarchyIncomingItem
    {
            HierarchySymbolItem Caller;
            std::vector<core::SourceRange> FromRanges;
    };

    struct CallHierarchyOutgoingItem
    {
            HierarchySymbolItem Callee;
            std::vector<core::SourceRange> FromRanges;
    };
} // namespace ink::toolchain::ide

#endif
