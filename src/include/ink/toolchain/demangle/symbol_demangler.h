#ifndef INK_TOOLCHAIN_DEMANGLE_SYMBOL_DEMANGLER_H
#define INK_TOOLCHAIN_DEMANGLE_SYMBOL_DEMANGLER_H

#include "ink/core/support/symbol_format.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ink::toolchain::demangle
{
    using DemangledEntityKind = core::symbol::EntityKind;

    struct DemangleFormatOptions
    {
            bool IncludeModulePath = true;
            bool IncludeDeclDisambiguators = false;
            bool IncludeSynthTag = true;
            bool IncludeEntityPrefix = true;
            bool StripLeadingUnderscore = true;
            // The v3 wire format omits target pointer width. Cross-target callers supply it.
            std::size_t PointerByteWidth = 0U;
    };

    struct SymbolMetadata
    {
            std::vector<std::uint8_t> CanonicalPayload;
            std::string ModulePath;
            std::string SourcePath;
            std::uint32_t Line = 0;
            std::uint32_t Column = 0;
    };

    class SymbolLookup
    {
        public:
            virtual ~SymbolLookup() = default;
            virtual std::optional<SymbolMetadata> lookupByHash(std::string_view KindTag, std::string_view Sha256LowerHex) const = 0;
    };

    struct DemangledSymbol
    {
            DemangledEntityKind Kind = DemangledEntityKind::Function;
            std::string KindTag;
            bool IsHashed = false;
            bool ResolvedFromMetadata = false;
            std::string CanonicalModulePath;
            std::string QualifiedName;
            std::string SynthSuffix;
            std::uint32_t WrapLayerDepth = 0;
            std::string Formatted;
            std::optional<std::string> HashHex;
            std::optional<SymbolMetadata> Metadata;
    };

    class SymbolDemangler final
    {
        public:
            static constexpr std::size_t MaxRecursionDepth = 128U;
            static constexpr std::size_t MaxOutputBytes = 65536U;
            static constexpr std::size_t MaxDecodedTypeBytes = 1024U * 1024U;

            static std::optional<DemangledSymbol> parse(std::string_view MangledName, const SymbolLookup* Lookup = nullptr, const DemangleFormatOptions& Options = {});
            static std::string format(const DemangledSymbol& Symbol, const DemangleFormatOptions& Options = {});
            static std::string demangleLine(std::string_view Line, const SymbolLookup* Lookup = nullptr, const DemangleFormatOptions& Options = {});
    };
} // namespace ink::toolchain::demangle

#endif
