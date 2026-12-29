#include "ink/inkmeta/container_writer.h"

#include "ink/core/support/byte_io.h"
#include "ink/core/support/macro_utils.h"
#include "ink/core/support/sha256.h"

#include <algorithm>
#include <array>
#include <limits>
#include <set>

namespace ink::inkmeta
{
    namespace
    {
        MetaError makeWriterError(MetaErrorKind Kind, std::string Message, MetaSectionKind Section = MetaSectionKind::None, std::uint32_t RecordIndex = 0xFFFF'FFFFU)
        {
            MetaError Error;
            Error.Kind = Kind;
            Error.Message = std::move(Message);
            Error.Section = Section;
            Error.RecordIndex = RecordIndex;
            return Error;
        }

        std::vector<std::uint8_t> encodeHeaderBytes(const FileHeader& Header, bool ZeroHash)
        {
            RecordPayloadWriter Out;
            Out.writeBytes(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(Header.Magic.data()), Header.Magic.size()));
            Out.writeU16LE(Header.FormatMajor);
            Out.writeU16LE(Header.FormatMinor);
            Out.writeU16LE(Header.HeaderSize);
            Out.writeU16LE(Header.SectionCount);
            Out.writeU64LE(Header.RequiredFeatures);
            Out.writeU64LE(Header.OptionalFeatures);
            Out.writeU64LE(Header.FileSize);
            Out.writeU64LE(Header.DirectoryOffset);
            Out.writeU64LE(ZeroHash ? 0ULL : Header.PayloadHash64);
            Out.writeU64LE(Header.Reserved);
            if (Header.HeaderSize > FileHeaderByteSize)
            {
                std::vector<std::uint8_t> Pad(Header.HeaderSize - FileHeaderByteSize, 0U);
                Out.writeBytes(Pad);
            }
            return Out.takeBytes();
        }
    } // namespace

    InkMetaContainerWriter::InkMetaContainerWriter()
    {
        for (std::size_t I = 1U; I < StandardSectionSlotCount; ++I)
        {
            const auto Kind = static_cast<MetaSectionKind>(I);
            if (isKnownSection(Kind))
            {
                Sections[I].Required = isStandardSectionRequired(Kind);
            }
        }
    }

    std::expected<LocalRef, MetaError> InkMetaContainerWriter::reserveRecordSlot(MetaSectionKind Section, MetaRecordKind Kind)
    {
        if (IsSealed)
        {
            return std::unexpected(makeWriterError(MetaErrorKind::InvalidRecordPayload, "cannot modify a sealed '.inkmeta' container writer", Section));
        }
        if (!isKnownSection(Section) || !isRecordKindAllowedInSection(Section, Kind))
        {
            return std::unexpected(makeWriterError(MetaErrorKind::InvalidRecordPayload, "record kind is not permitted in target section", Section));
        }
        auto& Buf = Sections[static_cast<std::size_t>(Section)];
        if (Buf.Records.size() >= std::numeric_limits<std::uint32_t>::max())
        {
            return std::unexpected(makeWriterError(MetaErrorKind::CapacityExceeded, "section record count exceeds u32 capacity", Section));
        }
        const auto Index = static_cast<std::uint32_t>(Buf.Records.size());
        RecordEntry Entry;
        Entry.RecordKind = Kind;
        Entry.RecordFlags = 0U;
        Entry.Size = 0U;
        Entry.OffsetInSection = 0ULL;
        Buf.Records.push_back(Entry);
        Buf.RecordPayloads.push_back(nullptr);
        Buf.FilledFlags.push_back(0U);
        return LocalRef{Section, Index};
    }

    std::expected<void, MetaError> InkMetaContainerWriter::fillReservedRecord(LocalRef Slot, MetaRecordKind Kind, std::span<const std::uint8_t> Payload)
    {
        std::vector<std::uint8_t> Copy(Payload.begin(), Payload.end());
        return fillReservedRecord(Slot, Kind, makeMemoryFrozenBytes(std::move(Copy)));
    }

    std::expected<void, MetaError> InkMetaContainerWriter::fillReservedRecord(LocalRef Slot, MetaRecordKind Kind, FrozenByteView Payload)
    {
        if (IsSealed)
        {
            return std::unexpected(makeWriterError(MetaErrorKind::InvalidRecordPayload, "cannot modify a sealed '.inkmeta' container writer", Slot.SectionKind, Slot.RecordIndex));
        }
        if (!Slot.isValid() || !isRecordKindAllowedInSection(Slot.SectionKind, Kind))
        {
            return std::unexpected(makeWriterError(MetaErrorKind::InvalidRecordPayload, "invalid slot or record kind", Slot.SectionKind, Slot.RecordIndex));
        }
        auto& Buf = Sections[static_cast<std::size_t>(Slot.SectionKind)];
        if (Slot.RecordIndex >= Buf.Records.size())
        {
            return std::unexpected(makeWriterError(MetaErrorKind::InvalidRecordPayload, "reserved record slot out of range", Slot.SectionKind, Slot.RecordIndex));
        }
        if (Buf.Records[Slot.RecordIndex].RecordKind != Kind)
        {
            return std::unexpected(makeWriterError(MetaErrorKind::InvalidRecordPayload, "record kind mismatch when filling reserved slot", Slot.SectionKind, Slot.RecordIndex));
        }
        if (Buf.FilledFlags[Slot.RecordIndex] != 0U)
        {
            return std::unexpected(makeWriterError(MetaErrorKind::InvalidRecordPayload, "reserved record slot was already filled", Slot.SectionKind, Slot.RecordIndex));
        }
        const std::uint64_t PayloadSize = Payload ? Payload->size() : 0ULL;
        if (PayloadSize > std::numeric_limits<std::uint32_t>::max())
        {
            return std::unexpected(makeWriterError(MetaErrorKind::CapacityExceeded, "record payload size exceeds u32 RecordEntry.Size limit", Slot.SectionKind, Slot.RecordIndex));
        }
        Buf.Records[Slot.RecordIndex].Size = static_cast<std::uint32_t>(PayloadSize);
        Buf.RecordPayloads[Slot.RecordIndex] = Payload ? std::move(Payload) : makeMemoryFrozenBytes(std::vector<std::uint8_t>{});
        Buf.FilledFlags[Slot.RecordIndex] = 1U;
        return {};
    }

    std::expected<LocalRef, MetaError> InkMetaContainerWriter::appendRecord(MetaSectionKind Section, MetaRecordKind Kind, std::span<const std::uint8_t> Payload)
    {
        auto Slot = reserveRecordSlot(Section, Kind);
        if (!Slot)
        {
            return std::unexpected(std::move(Slot.error()));
        }
        auto Fill = fillReservedRecord(*Slot, Kind, Payload);
        if (!Fill)
        {
            return std::unexpected(std::move(Fill.error()));
        }
        return *Slot;
    }

    std::expected<LocalRef, MetaError> InkMetaContainerWriter::appendRecord(MetaSectionKind Section, MetaRecordKind Kind, FrozenByteView Payload)
    {
        auto Slot = reserveRecordSlot(Section, Kind);
        if (!Slot)
        {
            return std::unexpected(std::move(Slot.error()));
        }
        auto Fill = fillReservedRecord(*Slot, Kind, std::move(Payload));
        if (!Fill)
        {
            return std::unexpected(std::move(Fill.error()));
        }
        return *Slot;
    }

    std::expected<FrozenByteView, MetaError> InkMetaContainerWriter::seal(std::uint64_t RequiredFeatures, std::uint64_t OptionalFeatures)
    {
        return sealWithOptions(RequiredFeatures, OptionalFeatures, ContainerSealOptions{});
    }

    std::expected<FrozenByteView, MetaError> InkMetaContainerWriter::sealWithOptions(std::uint64_t RequiredFeatures, std::uint64_t OptionalFeatures, const ContainerSealOptions& Options)
    {
        if (IsSealed)
        {
            return std::unexpected(makeWriterError(MetaErrorKind::InvalidRecordPayload, "container writer has already been sealed"));
        }
        if (Options.HeaderSize < FileHeaderByteSize)
        {
            return std::unexpected(makeWriterError(MetaErrorKind::InvalidRecordPayload, "container header size must be at least 64 bytes"));
        }

        // Verify all reserved slots were filled exactly once.
        for (std::size_t I = 1U; I < StandardSectionSlotCount; ++I)
        {
            const auto Section = static_cast<MetaSectionKind>(I);
            const auto& Buf = Sections[I];
            for (std::size_t R = 0U; R < Buf.Records.size(); ++R)
            {
                if (Buf.FilledFlags[R] != 1U)
                {
                    return std::unexpected(makeWriterError(MetaErrorKind::InvalidRecordPayload, "unfilled reserved record slot at container seal", Section, static_cast<std::uint32_t>(R)));
                }
            }
        }

        std::vector<SectionEntry> Directory;
        std::vector<FrozenByteView> BodySegments;
        std::uint64_t CurrentOffset = Options.HeaderSize;
        std::set<std::uint16_t> UsedSectionKinds;

        for (std::size_t I = 1U; I < StandardSectionSlotCount; ++I)
        {
            const auto Kind = static_cast<MetaSectionKind>(I);
            if (!isKnownSection(Kind))
            {
                continue;
            }
            auto& Buf = Sections[I];
            if (!Buf.Required && Buf.Records.empty() && !Options.IncludeEmptyDependenciesSection)
            {
                continue;
            }
            UsedSectionKinds.insert(static_cast<std::uint16_t>(Kind));
            SectionEntry Entry;
            Entry.Kind = Kind;
            Entry.Flags = Buf.Required ? SectionFlagRequired : 0U;
            Entry.RecordCount = static_cast<std::uint32_t>(Buf.Records.size());
            Entry.Offset = CurrentOffset;

            std::uint64_t PayloadBytes = 0ULL;
            for (std::size_t R = 0U; R < Buf.Records.size(); ++R)
            {
                Buf.Records[R].OffsetInSection = PayloadBytes;
                const auto NextPayload = checkedAddU64(PayloadBytes, Buf.Records[R].Size, "section payload offset");
                if (!NextPayload)
                {
                    return std::unexpected(NextPayload.error());
                }
                PayloadBytes = *NextPayload;
                if (Buf.Records[R].Size > 0U)
                {
                    BodySegments.push_back(Buf.RecordPayloads[R]);
                }
            }

            const auto IndexOffset = checkedAddU64(Entry.Offset, PayloadBytes, "section index offset");
            if (!IndexOffset)
            {
                return std::unexpected(IndexOffset.error());
            }
            Entry.IndexOffset = *IndexOffset;

            const auto IndexBytes = checkedMulU64(Buf.Records.size(), RecordEntryByteSize, "section index size");
            if (!IndexBytes)
            {
                return std::unexpected(IndexBytes.error());
            }
            const auto SectionSize = checkedAddU64(PayloadBytes, *IndexBytes, "section size");
            if (!SectionSize)
            {
                return std::unexpected(SectionSize.error());
            }
            Entry.Size = *SectionSize;

            if (!Buf.Records.empty())
            {
                RecordPayloadWriter IndexWriter;
                for (const RecordEntry& Rec : Buf.Records)
                {
                    IndexWriter.writeU16LE(static_cast<std::uint16_t>(Rec.RecordKind));
                    IndexWriter.writeU16LE(Rec.RecordFlags);
                    IndexWriter.writeU32LE(Rec.Size);
                    IndexWriter.writeU64LE(Rec.OffsetInSection);
                }
                BodySegments.push_back(makeMemoryFrozenBytes(IndexWriter.takeBytes()));
            }

            const auto NextOffset = checkedAddU64(CurrentOffset, Entry.Size, "next section offset");
            if (!NextOffset)
            {
                return std::unexpected(NextOffset.error());
            }
            CurrentOffset = *NextOffset;
            Directory.push_back(Entry);
        }

        for (const auto& Extra : Options.ExtraSections)
        {
            if (Extra.Kind == 0U || UsedSectionKinds.contains(Extra.Kind))
            {
                return std::unexpected(makeWriterError(MetaErrorKind::InvalidRecordPayload, "invalid or duplicate extra section kind"));
            }
            UsedSectionKinds.insert(Extra.Kind);
            if (Extra.LeadingGapBytes > 0ULL)
            {
                const auto AfterGap = checkedAddU64(CurrentOffset, Extra.LeadingGapBytes, "extra section gap");
                if (!AfterGap)
                {
                    return std::unexpected(AfterGap.error());
                }
                CurrentOffset = *AfterGap;
                BodySegments.push_back(makeMemoryFrozenBytes(std::vector<std::uint8_t>(static_cast<std::size_t>(Extra.LeadingGapBytes), 0U)));
            }
            SectionEntry Entry;
            Entry.Kind = static_cast<MetaSectionKind>(Extra.Kind);
            Entry.Flags = Extra.Required ? SectionFlagRequired : 0U;
            Entry.RecordCount = 0U;
            Entry.Offset = CurrentOffset;
            Entry.Size = static_cast<std::uint64_t>(Extra.Payload.size());
            const auto IndexOffset = checkedAddU64(Entry.Offset, Entry.Size, "extra section index offset");
            if (!IndexOffset)
            {
                return std::unexpected(IndexOffset.error());
            }
            Entry.IndexOffset = *IndexOffset;
            if (!Extra.Payload.empty())
            {
                BodySegments.push_back(makeMemoryFrozenBytes(Extra.Payload));
            }
            const auto NextOffset = checkedAddU64(CurrentOffset, Entry.Size, "next offset after extra section");
            if (!NextOffset)
            {
                return std::unexpected(NextOffset.error());
            }
            CurrentOffset = *NextOffset;
            Directory.push_back(Entry);
        }

        if (Directory.size() > std::numeric_limits<std::uint16_t>::max())
        {
            return std::unexpected(makeWriterError(MetaErrorKind::CapacityExceeded, "section count exceeds u16 limit"));
        }

        const std::uint64_t DirectoryOffset = CurrentOffset;
        const auto DirectoryBytes = checkedMulU64(Directory.size(), SectionEntryByteSize, "section directory size");
        if (!DirectoryBytes)
        {
            return std::unexpected(DirectoryBytes.error());
        }
        const auto FileSize = checkedAddU64(DirectoryOffset, *DirectoryBytes, "total '.inkmeta' file size");
        if (!FileSize)
        {
            return std::unexpected(FileSize.error());
        }

        RecordPayloadWriter DirWriter;
        for (const SectionEntry& Sec : Directory)
        {
            DirWriter.writeU16LE(static_cast<std::uint16_t>(Sec.Kind));
            DirWriter.writeU16LE(Sec.Flags);
            DirWriter.writeU32LE(Sec.RecordCount);
            DirWriter.writeU64LE(Sec.Offset);
            DirWriter.writeU64LE(Sec.Size);
            DirWriter.writeU64LE(Sec.IndexOffset);
        }
        FrozenByteView DirSegment = makeMemoryFrozenBytes(DirWriter.takeBytes());

        FileHeader Header;
        Header.FormatMajor = Options.FormatMajor;
        Header.FormatMinor = Options.FormatMinor;
        Header.HeaderSize = Options.HeaderSize;
        Header.SectionCount = static_cast<std::uint16_t>(Directory.size());
        Header.RequiredFeatures = RequiredFeatures;
        Header.OptionalFeatures = OptionalFeatures;
        Header.FileSize = *FileSize;
        Header.DirectoryOffset = DirectoryOffset;
        Header.PayloadHash64 = 0ULL;
        Header.Reserved = 0ULL;

        std::vector<FrozenByteView> ZeroHashSegments;
        ZeroHashSegments.reserve(BodySegments.size() + 2U);
        ZeroHashSegments.push_back(makeMemoryFrozenBytes(encodeHeaderBytes(Header, true)));
        for (const auto& Seg : BodySegments)
        {
            ZeroHashSegments.push_back(Seg);
        }
        ZeroHashSegments.push_back(DirSegment);

        FrozenByteView ZeroHashView = makeSegmentedFrozenBytes(std::move(ZeroHashSegments));
        auto Digest = hashFrozenBytes(*ZeroHashView);
        if (!Digest)
        {
            return std::unexpected(std::move(Digest.error()));
        }
        std::uint64_t PayloadHash64 = 0ULL;
        for (std::size_t I = 0U; I < 8U; ++I)
        {
            PayloadHash64 |= static_cast<std::uint64_t>((*Digest)[I]) << (I * 8U);
        }
        Header.PayloadHash64 = PayloadHash64;

        std::vector<FrozenByteView> FinalSegments;
        FinalSegments.reserve(BodySegments.size() + 2U);
        FinalSegments.push_back(makeMemoryFrozenBytes(encodeHeaderBytes(Header, false)));
        for (auto& Seg : BodySegments)
        {
            FinalSegments.push_back(std::move(Seg));
        }
        FinalSegments.push_back(std::move(DirSegment));

        SealedBytes = makeSegmentedFrozenBytes(std::move(FinalSegments));
        IsSealed = true;
        return SealedBytes;
    }

    std::expected<void, MetaError> InkMetaContainerWriter::writeAtomicallyToFile(std::string_view FinalPath) const
    {
        if (!IsSealed || !SealedBytes)
        {
            return std::unexpected(makeWriterError(MetaErrorKind::InvalidRecordPayload, "cannot write unsealed '.inkmeta' container"));
        }
        return writeFrozenBytesAtomically(*SealedBytes, FinalPath);
    }
} // namespace ink::inkmeta
