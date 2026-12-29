#ifndef INK_INKMETA_CONTAINER_READER_H
#define INK_INKMETA_CONTAINER_READER_H

#include "ink/inkmeta/meta_format.h"

#include <array>
#include <cstdint>
#include <expected>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace ink::inkmeta
{
    class InkMetaContainerReader final
    {
        public:
            static std::expected<std::unique_ptr<InkMetaContainerReader>, MetaError> openFile(std::string_view FilePath, std::uint64_t AcceptedFeatures = SupportedFeatures);
            static std::expected<std::unique_ptr<InkMetaContainerReader>, MetaError> openMemory(std::shared_ptr<const std::vector<std::uint8_t>> Buffer, std::uint64_t AcceptedFeatures = SupportedFeatures);
            static std::expected<std::unique_ptr<InkMetaContainerReader>, MetaError> openMemory(FrozenByteView Buffer, std::uint64_t AcceptedFeatures = SupportedFeatures);

            const FileHeader& header() const noexcept;
            std::span<const SectionEntry> sections() const noexcept;
            std::expected<void, MetaError> validateAllSectionIndices() const;
            std::uint64_t payloadHash64() const noexcept;
            bool hasSection(MetaSectionKind Section) const noexcept;
            std::uint32_t recordCount(MetaSectionKind Section) const noexcept;
            std::expected<MetaRecordKind, MetaError> recordKind(LocalRef Ref) const;
            std::expected<RecordPayloadReader, MetaError> readRecord(LocalRef Ref, MetaRecordKind ExpectedKind) const;
            std::expected<FrozenByteView, MetaError> recordView(LocalRef Ref, MetaRecordKind ExpectedKind) const;

        private:
            InkMetaContainerReader(FrozenByteView Storage, std::string ArtifactPath, std::uint64_t AcceptedFeatures);
            std::optional<MetaError> validateDirectory();
            std::optional<MetaError> ensureSectionIndexValidated(MetaSectionKind Section) const;
            std::expected<RecordEntry, MetaError> lookupValidatedRecord(LocalRef Ref) const;

            FrozenByteView Storage;
            std::string ArtifactPath;
            std::uint64_t AcceptedFeatures = SupportedFeatures;
            FileHeader Header;
            std::array<bool, StandardSectionSlotCount> SectionPresent{};
            mutable std::mutex ValidationMutex;
            mutable std::array<bool, StandardSectionSlotCount> SectionValidated{};
            mutable std::array<std::vector<RecordEntry>, StandardSectionSlotCount> SectionIndices{};
            std::array<SectionEntry, StandardSectionSlotCount> Directory{};
            std::vector<SectionEntry> AllDirectoryEntries;
    };
} // namespace ink::inkmeta

#endif
