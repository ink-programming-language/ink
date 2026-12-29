#ifndef INK_TOOLCHAIN_DOCGEN_DOC_BUILDER_H
#define INK_TOOLCHAIN_DOCGEN_DOC_BUILDER_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/source/source_manager.h"
#include "ink/hir/types.h"
#include "ink/inkmeta/package_metadata_store.h"
#include "ink/sema/session/sema_ids.h"
#include "ink/sema/session/sema_session.h"
#include "ink/toolchain/docgen/doc_model.h"

#include <expected>
#include <optional>
#include <span>
#include <string>

namespace ink::toolchain::docgen
{
    class DocCommentExtractor final
    {
        public:
            DocCommentExtractor(const core::SourceManager& Sources, std::span<const DocSourceInput> Inputs);

            DocBody extractDocBody(const sema::SemaSession& Session, hir::DefId DeclDef) const;
            std::optional<std::string> extractDocMarkdown(const sema::SemaSession& Session, hir::DefId DeclDef) const;

        private:
            const core::SourceManager& Sources;
            std::span<const DocSourceInput> Inputs;
    };

    class DocModelBuilder final
    {
        public:
            explicit DocModelBuilder(const DocCommentExtractor* Extractor = nullptr);

            std::expected<DocPackageModel, core::Diagnostic> buildFromSession(sema::SemaSession& Session, std::span<const sema::ModuleId> Modules, const DocBuildOptions& Options);
            std::expected<DocPackageModel, core::Diagnostic> buildFromMetadata(inkmeta::PackageMetadataStore& Store, const DocBuildOptions& Options, const DocPackageModel* PublishedDocs = nullptr);

        private:
            const DocCommentExtractor* Extractor = nullptr;
    };
} // namespace ink::toolchain::docgen

#endif
