#ifndef INK_TOOLCHAIN_IDE_IDE_TYPES_H
#define INK_TOOLCHAIN_IDE_IDE_TYPES_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/core/source/text_edit.h"
#include "ink/core/support/cancellation.h"
#include "ink/sema/check/overload_resolver.h"
#include "ink/sema/comptime/sandbox_file_reader.h"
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
} // namespace ink::toolchain::ide

#endif
