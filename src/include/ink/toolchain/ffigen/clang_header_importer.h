#ifndef INK_TOOLCHAIN_FFIGEN_CLANG_HEADER_IMPORTER_H
#define INK_TOOLCHAIN_FFIGEN_CLANG_HEADER_IMPORTER_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/toolchain/driver/driver_options.h"

#include <expected>
#include <string>
#include <string_view>
#include <vector>

namespace ink::toolchain::ffigen
{
    struct HeaderImportOptions
    {
            driver::TargetSpecInput TargetSpec;
            std::vector<std::string> AllowlistFunctions;
            std::vector<std::string> AllowlistTypes;
            std::vector<std::string> AllowlistVars;
            std::vector<std::string> BlocklistItems;
            std::vector<std::string> OpaqueTypes;
            std::vector<std::string> ClangArgs;
    };

    class ClangHeaderImporter final
    {
        public:
            static bool isClangImportEnabled() noexcept;
            static std::expected<std::string, core::Diagnostic> importHeader(std::string_view HeaderPath, const HeaderImportOptions& Options = {});
    };
} // namespace ink::toolchain::ffigen

#endif
