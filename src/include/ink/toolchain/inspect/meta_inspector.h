#ifndef INK_TOOLCHAIN_INSPECT_META_INSPECTOR_H
#define INK_TOOLCHAIN_INSPECT_META_INSPECTOR_H

#include "ink/inkmeta/container_reader.h"
#include "ink/inkmeta/meta_format.h"
#include "ink/inkmeta/package_metadata_store.h"
#include "ink/toolchain/demangle/symbol_demangler.h"

#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace ink::toolchain::inspect
{
    enum class OutputFormat : std::uint8_t
    {
        Text,
        Json,
    };

    struct MetaDumpOptions
    {
            OutputFormat Format = OutputFormat::Text;
            std::optional<inkmeta::MetaSectionKind> OnlySection;
            std::optional<std::string> FilterModulePath;
            std::optional<std::string> FilterSymbolPattern;
            bool IncludeLayouts = false;
            bool IncludeVTables = false;
            bool IncludeInterfaceTables = false;
            bool IncludeStartupManifest = false;
            bool IncludeHirBodies = false;
            bool IncludeDependencies = false;
            bool DemangleSymbols = true;
    };

    class InkMetaSymbolLookup : public demangle::SymbolLookup
    {
        public:
            virtual std::optional<std::string> lookupSignature(std::string_view StrippedMangledName) const = 0;
    };

    class InkMetaInspector final
    {
        public:
            static std::expected<std::string, inkmeta::MetaError> inspectHeaderAndManifest(const inkmeta::InkMetaContainerReader& Reader, OutputFormat Format);
            static std::expected<void, inkmeta::MetaError> verifyAllRecords(inkmeta::PackageStoreRegistry& Registry, inkmeta::PackageMetadataStore& TargetStore);
            static std::expected<std::string, inkmeta::MetaError> dumpStore(inkmeta::PackageStoreRegistry& Registry, inkmeta::PackageMetadataStore& TargetStore, const MetaDumpOptions& Options);
            static std::optional<inkmeta::MetaSectionKind> parseSectionName(std::string_view Name) noexcept;
    };

    std::expected<std::unique_ptr<demangle::SymbolLookup>, inkmeta::MetaError> buildSymbolLookup(std::span<const std::string> MetadataPaths);
    std::expected<std::unique_ptr<InkMetaSymbolLookup>, inkmeta::MetaError> buildDetailedSymbolLookup(std::span<const std::string> MetadataPaths);
} // namespace ink::toolchain::inspect

#endif
