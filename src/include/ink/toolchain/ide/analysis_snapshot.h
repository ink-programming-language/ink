#ifndef INK_TOOLCHAIN_IDE_ANALYSIS_SNAPSHOT_H
#define INK_TOOLCHAIN_IDE_ANALYSIS_SNAPSHOT_H

#include "ink/toolchain/ide/ide_types.h"

#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ink::toolchain::ide
{
    class AnalysisHost;

    class AnalysisSnapshot final
    {
        public:
            std::optional<DocumentSnapshot> document(std::string_view CanonicalPath) const;
            std::vector<std::string> differingResourcePaths(std::string_view ConsumerPath) const;
            std::expected<std::vector<core::Diagnostic>, QueryCancelStatus> diagnostics(std::string_view CanonicalPath, CancellationToken Cancel) const;
            std::optional<FileLocation> diagnosticLocation(std::string_view QueryPath, core::SourceId Source, core::SourceRange Span) const;
            std::expected<std::vector<core::SourceRange>, QueryCancelStatus> inactivePreprocessorRanges(std::string_view CanonicalPath, CancellationToken Cancel) const;
            std::expected<std::vector<SemanticTokenSpan>, QueryCancelStatus> semanticTokens(std::string_view CanonicalPath, CancellationToken Cancel) const;
            std::expected<std::vector<InlayHintItem>, QueryCancelStatus> inlayHints(std::string_view CanonicalPath, core::SourceRange Range, CancellationToken Cancel) const;
            std::expected<std::optional<HoverResult>, QueryCancelStatus> hover(const FilePosition& Pos, CancellationToken Cancel) const;
            std::expected<std::vector<FileLocation>, QueryCancelStatus> gotoDefinition(const FilePosition& Pos, CancellationToken Cancel) const;
            std::expected<std::vector<FileLocation>, QueryCancelStatus> gotoTypeDefinition(const FilePosition& Pos, CancellationToken Cancel) const;
            std::expected<std::vector<FileLocation>, QueryCancelStatus> gotoImplementation(const FilePosition& Pos, CancellationToken Cancel) const;
            std::expected<std::vector<FileLocation>, QueryCancelStatus> findReferences(const FilePosition& Pos, bool IncludeDeclaration, CancellationToken Cancel) const;
            std::expected<std::vector<DocumentHighlightItem>, QueryCancelStatus> documentHighlights(const FilePosition& Pos, CancellationToken Cancel) const;
            std::expected<std::vector<DocumentSymbolItem>, QueryCancelStatus> documentSymbols(std::string_view CanonicalPath, CancellationToken Cancel) const;
            std::expected<std::vector<WorkspaceSymbolItem>, QueryCancelStatus> workspaceSymbols(std::string_view Query, CancellationToken Cancel) const;
            std::expected<std::vector<FoldingRangeItem>, QueryCancelStatus> foldingRanges(std::string_view CanonicalPath, CancellationToken Cancel) const;
            std::expected<std::vector<SelectionRangeChain>, QueryCancelStatus> selectionRanges(std::string_view CanonicalPath, std::span<const std::uint32_t> ByteOffsets, CancellationToken Cancel) const;
            std::expected<std::vector<HierarchySymbolItem>, QueryCancelStatus> prepareTypeHierarchy(const FilePosition& Pos, CancellationToken Cancel) const;
            std::expected<std::vector<HierarchySymbolItem>, QueryCancelStatus> typeHierarchySupertypes(const HierarchySymbolItem& Item, CancellationToken Cancel) const;
            std::expected<std::vector<HierarchySymbolItem>, QueryCancelStatus> typeHierarchySubtypes(const HierarchySymbolItem& Item, CancellationToken Cancel) const;
            std::expected<std::vector<HierarchySymbolItem>, QueryCancelStatus> prepareCallHierarchy(const FilePosition& Pos, CancellationToken Cancel) const;
            std::expected<std::vector<CallHierarchyIncomingItem>, QueryCancelStatus> callHierarchyIncomingCalls(const HierarchySymbolItem& Item, CancellationToken Cancel) const;
            std::expected<std::vector<CallHierarchyOutgoingItem>, QueryCancelStatus> callHierarchyOutgoingCalls(const HierarchySymbolItem& Item, CancellationToken Cancel) const;
            std::expected<std::vector<CompletionCandidate>, QueryCancelStatus> completions(const FilePosition& Pos, CancellationToken Cancel) const;
            std::expected<std::optional<SignatureHelpResult>, QueryCancelStatus> signatureHelp(const FilePosition& Pos, CancellationToken Cancel) const;
            std::expected<std::optional<WorkspaceEdit>, QueryCancelStatus> prepareAndComputeRename(const FilePosition& Pos, std::string_view NewName, CancellationToken Cancel) const;
            std::expected<std::vector<CodeAction>, QueryCancelStatus> codeActions(std::string_view CanonicalPath, core::SourceRange Range, CancellationToken Cancel) const;
            std::expected<std::optional<MetaExpansionView>, QueryCancelStatus> expandMetaAt(const FilePosition& Pos, CancellationToken Cancel) const;
            std::expected<std::optional<LayoutInspectionView>, QueryCancelStatus> inspectLayoutAt(const FilePosition& Pos, CancellationToken Cancel) const;
            std::expected<std::optional<std::string>, QueryCancelStatus> viewHirAt(const FilePosition& Pos, CancellationToken Cancel) const;
            std::expected<std::vector<core::TextEdit>, QueryCancelStatus> formatFile(std::string_view CanonicalPath, std::optional<core::SourceRange> Range, CancellationToken Cancel) const;

            std::uint64_t generation() const noexcept;
            bool isWorkspaceMode() const noexcept;

        private:
            friend class AnalysisHost;
            struct SnapshotData;
            std::shared_ptr<const SnapshotData> Data;
    };
} // namespace ink::toolchain::ide

#endif
