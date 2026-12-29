#ifndef INK_TOOLCHAIN_FFIGEN_C_HEADER_EXPORTER_H
#define INK_TOOLCHAIN_FFIGEN_C_HEADER_EXPORTER_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/inkmeta/package_metadata_store.h"
#include "ink/target/target_context.h"

#include <cstdint>
#include <expected>
#include <optional>
#include <string>

namespace ink::toolchain::ffigen
{
    enum class ExportLanguage : std::uint8_t
    {
        C11,
        Cpp17,
    };

    struct HeaderExportOptions
    {
            ExportLanguage Language = ExportLanguage::C11;
            std::optional<std::string> IncludeGuardMacro;
            std::optional<std::string> CppNamespace;
            std::optional<std::string> DllImportMacro;
            bool EmitStaticLayoutAsserts = true;
    };

    class CHeaderExporter final
    {
        public:
            static std::expected<std::string, core::Diagnostic> exportHeader(inkmeta::PackageStoreRegistry& Registry, inkmeta::PackageMetadataStore& TargetStore, const target::TargetContext& Target, const HeaderExportOptions& Options = {});
    };
} // namespace ink::toolchain::ffigen

#endif
