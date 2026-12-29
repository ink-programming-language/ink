#ifndef INK_TOOLCHAIN_INSPECT_ABI_DIFFER_H
#define INK_TOOLCHAIN_INSPECT_ABI_DIFFER_H

#include "ink/inkmeta/meta_format.h"
#include "ink/inkmeta/package_metadata_store.h"
#include "ink/toolchain/inspect/meta_inspector.h"

#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

namespace ink::toolchain::inspect
{
    struct AbiDiffEntry
    {
            enum class Impact : std::uint8_t
            {
                None,
                Addition,
                Changed,
                Breaking,
            };

            Impact SourceImpact = Impact::None;
            Impact AbiImpact = Impact::None;
            std::string ModulePath;
            std::string EntityName;
            std::string Description;
    };

    std::string_view impactName(AbiDiffEntry::Impact Value) noexcept;

    class AbiSurfaceDiffer final
    {
        public:
            static std::expected<std::vector<AbiDiffEntry>, inkmeta::MetaError> compare(inkmeta::PackageStoreRegistry& BaselineRegistry, inkmeta::PackageMetadataStore& Baseline, inkmeta::PackageStoreRegistry& CandidateRegistry, inkmeta::PackageMetadataStore& Candidate);
            static std::vector<AbiDiffEntry> filterEntries(std::span<const AbiDiffEntry> Entries, bool AbiOnly);
            static bool hasBreakingChange(std::span<const AbiDiffEntry> Entries, bool AbiOnly) noexcept;
            static std::string formatDiff(std::span<const AbiDiffEntry> Entries, OutputFormat Format, bool AbiOnly);
    };
} // namespace ink::toolchain::inspect

#endif
