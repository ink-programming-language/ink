#ifndef INK_TOOLCHAIN_DOCGEN_DOC_MODEL_H
#define INK_TOOLCHAIN_DOCGEN_DOC_MODEL_H

#include "ink/core/source/source_id.h"
#include "ink/core/source/source_range.h"
#include "ink/frontend/ast/ast_common.h"
#include "ink/sema/session/sem_decl.h"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace ink::toolchain::docgen
{
    enum class DocOutputFormat : std::uint8_t
    {
        Html,
        Markdown,
        Json,
    };

    enum class DocBodyStatus : std::uint8_t
    {
        Present,
        Absent,
        Unavailable,
    };

    struct DocBody
    {
            DocBodyStatus Status = DocBodyStatus::Unavailable;
            std::string Markdown;
            std::optional<core::SourceId> OriginalSource;
            std::vector<core::SourceRange> OriginalLines;
    };

    struct ResolvedDocLink
    {
            core::SourceRange MarkdownSpan;
            std::string TargetDeclKeyBytes;
    };

    struct UnverifiedDocLink
    {
            core::SourceRange MarkdownSpan;
            std::string Reason;
    };

    struct InvalidDocLink
    {
            core::SourceRange MarkdownSpan;
            std::string TargetText;
            std::string Reason;
    };

    struct DocItemEntry
    {
            std::string StableDeclKeyBytes;
            std::string CanonicalPath;
            std::string ModulePath;
            std::string DisplayName;
            sema::SemDeclKind Kind = sema::SemDeclKind::Function;
            frontend::ast::VisibilityKind Visibility = frontend::ast::VisibilityKind::Default;
            std::string RenderedSignature;
            DocBody DocMarkdown;
            std::vector<ResolvedDocLink> ResolvedLinks;
            std::vector<UnverifiedDocLink> UnverifiedLinks;
            std::vector<core::SourceRange> InvalidLinks;
            std::vector<InvalidDocLink> InvalidLinkDetails;
            std::vector<std::string> ImplementedInterfaces;
            std::vector<std::string> VisibleExtendMethods;
            std::optional<std::uint64_t> ByteSize;
            std::optional<std::uint64_t> ByteAlign;
            std::optional<std::string> ComptimeValueText;
            bool IsComptimeOnly = false;
            bool IsDeprecated = false;
    };

    struct DocPackageModel
    {
            std::optional<std::array<std::uint8_t, 16>> BuildUuid;
            std::string PackageName;
            std::string SemVer;
            std::string TargetTriple;
            std::vector<DocItemEntry> Items;
            std::vector<std::string> UnverifiedItems;
    };

    struct DocBuildOptions
    {
            bool IncludePrivateItems = false;
            bool CheckCrossLinks = false;
            std::unordered_map<std::string, std::string> ExternHtmlRootUrls;
            std::span<const DocPackageModel> TargetIndexes;
    };

    struct DocSourceInput
    {
            core::SourceId Source;
            std::span<const core::SourceRange> LineComments;
    };
} // namespace ink::toolchain::docgen

#endif
