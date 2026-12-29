#ifndef INK_INKMETA_CONTAINER_WRITER_H
#define INK_INKMETA_CONTAINER_WRITER_H

#include "ink/inkmeta/meta_format.h"

#include <array>
#include <cstdint>
#include <expected>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace ink::inkmeta
{
    struct ContainerSealOptions
    {
            std::uint16_t FormatMajor = SupportedFormatMajor;
            std::uint16_t FormatMinor = currentFormatMinor();
            std::uint16_t HeaderSize = static_cast<std::uint16_t>(FileHeaderByteSize);
            bool IncludeEmptyDependenciesSection = false;
            // Optional raw custom sections for historical and unknown-section container tests.
            struct RawExtraSection
            {
                    std::uint16_t Kind = 0;
                    bool Required = false;
                    std::vector<std::uint8_t> Payload;
                    std::uint64_t LeadingGapBytes = 0;
            };
            std::vector<RawExtraSection> ExtraSections;
    };

    class InkMetaContainerWriter final
    {
        public:
            InkMetaContainerWriter();

            std::expected<LocalRef, MetaError> reserveRecordSlot(MetaSectionKind Section, MetaRecordKind Kind);
            std::expected<void, MetaError> fillReservedRecord(LocalRef Slot, MetaRecordKind Kind, std::span<const std::uint8_t> Payload);
            std::expected<void, MetaError> fillReservedRecord(LocalRef Slot, MetaRecordKind Kind, FrozenByteView Payload);
            std::expected<LocalRef, MetaError> appendRecord(MetaSectionKind Section, MetaRecordKind Kind, std::span<const std::uint8_t> Payload);
            std::expected<LocalRef, MetaError> appendRecord(MetaSectionKind Section, MetaRecordKind Kind, FrozenByteView Payload);

            std::expected<FrozenByteView, MetaError> seal(std::uint64_t RequiredFeatures, std::uint64_t OptionalFeatures);
            std::expected<FrozenByteView, MetaError> sealWithOptions(std::uint64_t RequiredFeatures, std::uint64_t OptionalFeatures, const ContainerSealOptions& Options);
            std::expected<void, MetaError> writeAtomicallyToFile(std::string_view FinalPath) const;

        private:
            struct SectionBuffer
            {
                    bool Required = false;
                    std::vector<FrozenByteView> RecordPayloads;
                    std::vector<RecordEntry> Records;
                    std::vector<std::uint8_t> FilledFlags;
            };

            std::array<SectionBuffer, StandardSectionSlotCount> Sections{};
            FrozenByteView SealedBytes;
            bool IsSealed = false;
    };
} // namespace ink::inkmeta

#endif
