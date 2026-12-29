#ifndef INK_TOOLCHAIN_DOCGEN_DOC_RENDERER_H
#define INK_TOOLCHAIN_DOCGEN_DOC_RENDERER_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/toolchain/docgen/doc_model.h"

#include <expected>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>

namespace ink::toolchain::docgen
{
    class DocRenderer
    {
        public:
            virtual ~DocRenderer() = default;
            virtual std::expected<void, core::Diagnostic> render(std::span<const DocPackageModel> Packages, std::string_view OutputDir, std::string_view BaseUrl) const = 0;
    };

    std::unique_ptr<DocRenderer> createDocRenderer(DocOutputFormat Format, std::unordered_map<std::string, std::string> ExternHtmlRootUrls = {});
    std::string serializeDocModelsToJson(std::span<const DocPackageModel> Packages);
} // namespace ink::toolchain::docgen

#endif
