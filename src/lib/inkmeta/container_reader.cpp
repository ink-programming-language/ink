#include "ink/inkmeta/container_reader.h"

#include "ink/core/support/macro_utils.h"
#include "ink/core/support/sha256.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <limits>
#include <set>
#include <utility>

namespace ink::inkmeta
{
    namespace
    {
        MetaError makeCorruptError(std::string_view Path, std::string Message, MetaSectionKind Section = MetaSectionKind::None, std::uint32_t RecordIndex = 0xFFFF'FFFFU, std::uint64_t ByteOffset = 0ULL)
        {
            MetaError Error;
            Error.Kind = MetaErrorKind::ContainerCorrupted;
            Error.ArtifactPath = std::string(Path);
            Error.Message = std::move(Message);
            Error.Section = Section;
            Error.RecordIndex = RecordIndex;
            Error.ByteOffset = ByteOffset;
            return Error;
        }

        MetaError makePayloadError(std::string_view Path, std::string Message, MetaSectionKind Section, std::uint32_t RecordIndex, std::uint64_t ByteOffset = 0ULL)
        {
            MetaError Error;
            Error.Kind = MetaErrorKind::InvalidRecordPayload;
            Error.ArtifactPath = std::string(Path);
            Error.Message = std::move(Message);
            Error.Section = Section;
            Error.RecordIndex = RecordIndex;
            Error.ByteOffset = ByteOffset;
            return Error;
        }

        bool checkDisjointIntervals(std::vector<std::pair<std::uint64_t, std::uint64_t>>& Intervals) noexcept
        {
            std::sort(Intervals.begin(), Intervals.end());
            for (std::size_t I = 1U; I < Intervals.size(); ++I)
            {
                if (Intervals[I].first < Intervals[I - 1U].second)
                {
                    return false;
                }
            }
            return true;
        }
    } // namespace

    InkMetaContainerReader::InkMetaContainerReader(FrozenByteView Storage, std::string ArtifactPath, std::uint64_t AcceptedFeatures)
        : Storage(std::move(Storage)),
          ArtifactPath(std::move(ArtifactPath)),
          AcceptedFeatures(AcceptedFeatures)
    {
    }

    std::expected<std::unique_ptr<InkMetaContainerReader>, MetaError> InkMetaContainerReader::openFile(std::string_view FilePath, std::uint64_t AcceptedFeatures)
    {
        auto Bytes = openFileFrozenBytes(FilePath);
        if (!Bytes)
        {
            return std::unexpected(std::move(Bytes.error()));
        }
        std::unique_ptr<InkMetaContainerReader> Reader(new InkMetaContainerReader(std::move(*Bytes), std::string(FilePath), AcceptedFeatures));
        if (auto Err = Reader->validateDirectory())
        {
            return std::unexpected(std::move(*Err));
        }
        return Reader;
    }

    std::expected<std::unique_ptr<InkMetaContainerReader>, MetaError> InkMetaContainerReader::openMemory(std::shared_ptr<const std::vector<std::uint8_t>> Buffer, std::uint64_t AcceptedFeatures)
    {
        return openMemory(makeMemoryFrozenBytes(std::move(Buffer)), AcceptedFeatures);
    }

    std::expected<std::unique_ptr<InkMetaContainerReader>, MetaError> InkMetaContainerReader::openMemory(FrozenByteView Buffer, std::uint64_t AcceptedFeatures)
    {
        if (!Buffer)
        {
            return std::unexpected(makeCorruptError("<memory>", "null '.inkmeta' storage view"));
        }
        std::unique_ptr<InkMetaContainerReader> Reader(new InkMetaContainerReader(std::move(Buffer), "<memory>", AcceptedFeatures));
        if (auto Err = Reader->validateDirectory())
        {
            return std::unexpected(std::move(*Err));
        }
        return Reader;
    }

    const FileHeader& InkMetaContainerReader::header() const noexcept
    {
        return Header;
    }

    std::span<const SectionEntry> InkMetaContainerReader::sections() const noexcept
    {
        return AllDirectoryEntries;
    }

    std::uint64_t InkMetaContainerReader::payloadHash64() const noexcept
    {
        return Header.PayloadHash64;
    }

    bool InkMetaContainerReader::hasSection(MetaSectionKind Section) const noexcept
    {
        return isKnownSection(Section) && SectionPresent[static_cast<std::size_t>(Section)];
    }

    std::uint32_t InkMetaContainerReader::recordCount(MetaSectionKind Section) const noexcept
    {
        return hasSection(Section) ? Directory[static_cast<std::size_t>(Section)].RecordCount : 0U;
    }

    std::optional<MetaError> InkMetaContainerReader::validateDirectory()
    {
        const std::uint64_t ActualSize = Storage->size();
        if (ActualSize < FileHeaderByteSize)
        {
            return makeCorruptError(ArtifactPath, "truncated '.inkmeta' header (" + std::to_string(ActualSize) + " bytes)");
        }

        std::array<std::uint8_t, FileHeaderByteSize> HeaderBuf{};
        if (auto Status = Storage->read(0ULL, HeaderBuf); !Status)
        {
            auto Err = std::move(Status.error());
            if (Err.ArtifactPath.empty())
            {
                Err.ArtifactPath = ArtifactPath;
            }
            return Err;
        }

        RecordPayloadReader Hr(HeaderBuf);
        std::span<const std::uint8_t> MagicSlice;
        if (!Hr.readBytes(8U, MagicSlice) || std::memcmp(MagicSlice.data(), "INKMETA\0", 8U) != 0)
        {
            return makeCorruptError(ArtifactPath, "invalid '.inkmeta' magic bytes");
        }
        std::memcpy(Header.Magic.data(), MagicSlice.data(), 8U);
        if (!Hr.readU16LE(Header.FormatMajor) || !Hr.readU16LE(Header.FormatMinor) || !Hr.readU16LE(Header.HeaderSize) || !Hr.readU16LE(Header.SectionCount) || !Hr.readU64LE(Header.RequiredFeatures) || !Hr.readU64LE(Header.OptionalFeatures) || !Hr.readU64LE(Header.FileSize) || !Hr.readU64LE(Header.DirectoryOffset) || !Hr.readU64LE(Header.PayloadHash64) || !Hr.readU64LE(Header.Reserved))
        {
            return makeCorruptError(ArtifactPath, "failed to decode '.inkmeta' header fields");
        }

        if (Header.FormatMajor != SupportedFormatMajor)
        {
            return makeCorruptError(ArtifactPath, "unsupported '.inkmeta' format major version " + std::to_string(Header.FormatMajor));
        }
        if (Header.HeaderSize < FileHeaderByteSize || Header.HeaderSize > ActualSize)
        {
            return makeCorruptError(ArtifactPath, "invalid '.inkmeta' header size " + std::to_string(Header.HeaderSize));
        }
        if (Header.Reserved != 0ULL)
        {
            return makeCorruptError(ArtifactPath, "non-zero reserved field in '.inkmeta' header");
        }
        if (Header.FileSize != ActualSize)
        {
            return makeCorruptError(ArtifactPath, "header FileSize (" + std::to_string(Header.FileSize) + ") does not match actual file size (" + std::to_string(ActualSize) + ")");
        }
        if ((Header.RequiredFeatures & ~AcceptedFeatures) != 0ULL)
        {
            return makeCorruptError(ArtifactPath, "unsupported required feature bits in '.inkmeta' header");
        }

        // Verify SHA-256 integrity hash (with bytes 48..55 zeroed).
        core::Sha256Hasher Hasher;
        std::array<std::uint8_t, FileHeaderByteSize> ZeroedHeader = HeaderBuf;
        std::memset(ZeroedHeader.data() + 48U, 0, 8U);
        Hasher.update(ZeroedHeader);

        std::array<std::uint8_t, 65536U> Window{};
        std::uint64_t Offset = FileHeaderByteSize;
        while (Offset < ActualSize)
        {
            const std::size_t Chunk = static_cast<std::size_t>(std::min<std::uint64_t>(Window.size(), ActualSize - Offset));
            if (auto Status = Storage->read(Offset, std::span<std::uint8_t>(Window.data(), Chunk)); !Status)
            {
                auto Err = std::move(Status.error());
                if (Err.ArtifactPath.empty())
                {
                    Err.ArtifactPath = ArtifactPath;
                }
                return Err;
            }
            Hasher.update(std::span<const std::uint8_t>(Window.data(), Chunk));
            Offset += Chunk;
        }
        const core::Sha256Digest Digest = Hasher.finalize();
        std::uint64_t ComputedHash64 = 0ULL;
        for (std::size_t I = 0U; I < 8U; ++I)
        {
            ComputedHash64 |= static_cast<std::uint64_t>(Digest[I]) << (I * 8U);
        }
        if (ComputedHash64 != Header.PayloadHash64)
        {
            return makeCorruptError(ArtifactPath, "'.inkmeta' PayloadHash64 integrity mismatch");
        }

        const auto DirBytes = checkedMulU64(Header.SectionCount, SectionEntryByteSize, "section directory bytes", ArtifactPath);
        if (!DirBytes)
        {
            return makeCorruptError(ArtifactPath, "section directory size overflow");
        }
        const auto DirEnd = checkedAddU64(Header.DirectoryOffset, *DirBytes, "section directory end", ArtifactPath);
        if (!DirEnd || Header.DirectoryOffset < Header.HeaderSize || *DirEnd > ActualSize)
        {
            return makeCorruptError(ArtifactPath, "section directory lies outside file bounds");
        }

        std::vector<std::uint8_t> DirRaw(static_cast<std::size_t>(*DirBytes));
        if (!DirRaw.empty())
        {
            if (auto Status = Storage->read(Header.DirectoryOffset, DirRaw); !Status)
            {
                auto Err = std::move(Status.error());
                if (Err.ArtifactPath.empty())
                {
                    Err.ArtifactPath = ArtifactPath;
                }
                return Err;
            }
        }

        std::vector<std::pair<std::uint64_t, std::uint64_t>> Intervals;
        Intervals.reserve(Header.SectionCount + 2U);
        Intervals.emplace_back(0ULL, Header.HeaderSize);
        if (*DirBytes > 0ULL)
        {
            Intervals.emplace_back(Header.DirectoryOffset, *DirEnd);
        }

        std::set<std::uint16_t> SeenKinds;
        AllDirectoryEntries.reserve(Header.SectionCount);
        RecordPayloadReader Dr(DirRaw);
        for (std::uint16_t I = 0U; I < Header.SectionCount; ++I)
        {
            SectionEntry Entry;
            std::uint16_t RawKind = 0U;
            if (!Dr.readU16LE(RawKind) || !Dr.readU16LE(Entry.Flags) || !Dr.readU32LE(Entry.RecordCount) || !Dr.readU64LE(Entry.Offset) || !Dr.readU64LE(Entry.Size) || !Dr.readU64LE(Entry.IndexOffset))
            {
                return makeCorruptError(ArtifactPath, "failed to decode section directory entry");
            }
            Entry.Kind = static_cast<MetaSectionKind>(RawKind);
            if (RawKind == 0U)
            {
                return makeCorruptError(ArtifactPath, "section kind 0 is reserved and invalid");
            }
            if (!SeenKinds.insert(RawKind).second)
            {
                return makeCorruptError(ArtifactPath, "duplicate section kind " + std::to_string(RawKind));
            }
            if ((Entry.Flags & ~SectionFlagRequired) != 0U)
            {
                return makeCorruptError(ArtifactPath, "undefined flags set on section " + std::to_string(RawKind));
            }
            const bool MarkedRequired = (Entry.Flags & SectionFlagRequired) != 0U;
            const auto SecEnd = checkedAddU64(Entry.Offset, Entry.Size, "section end", ArtifactPath);
            if (!SecEnd || Entry.Offset < Header.HeaderSize || *SecEnd > ActualSize)
            {
                return makeCorruptError(ArtifactPath, "section " + std::to_string(RawKind) + " lies outside file bounds");
            }
            if (Entry.Size > 0ULL)
            {
                Intervals.emplace_back(Entry.Offset, *SecEnd);
            }
            if (isKnownSection(Entry.Kind))
            {
                if (MarkedRequired != isStandardSectionRequired(Entry.Kind))
                {
                    return makeCorruptError(ArtifactPath, "section '" + std::string(sectionName(Entry.Kind)) + "' has mismatched required flag");
                }
                SectionPresent[static_cast<std::size_t>(Entry.Kind)] = true;
                Directory[static_cast<std::size_t>(Entry.Kind)] = Entry;
            }
            else if (MarkedRequired)
            {
                return makeCorruptError(ArtifactPath, "unknown required section kind " + std::to_string(RawKind));
            }
            AllDirectoryEntries.push_back(Entry);
        }

        if (!checkDisjointIntervals(Intervals))
        {
            return makeCorruptError(ArtifactPath, "overlapping header, directory, or section intervals");
        }

        for (std::size_t I = 1U; I < StandardSectionSlotCount; ++I)
        {
            const auto Kind = static_cast<MetaSectionKind>(I);
            if (isKnownSection(Kind) && isStandardSectionRequired(Kind) && !SectionPresent[I])
            {
                return makeCorruptError(ArtifactPath, "missing required section '" + std::string(sectionName(Kind)) + "'");
            }
        }
        return std::nullopt;
    }

    std::optional<MetaError> InkMetaContainerReader::ensureSectionIndexValidated(MetaSectionKind Section) const
    {
        if (!hasSection(Section))
        {
            return makeCorruptError(ArtifactPath, "requested section is absent", Section);
        }
        const std::size_t Slot = static_cast<std::size_t>(Section);
        std::lock_guard<std::mutex> Lock(ValidationMutex);
        if (SectionValidated[Slot])
        {
            return std::nullopt;
        }
        const SectionEntry& Sec = Directory[Slot];
        const std::uint64_t SecEnd = Sec.Offset + Sec.Size;
        const auto IndexBytes = checkedMulU64(Sec.RecordCount, RecordEntryByteSize, "section index bytes", ArtifactPath);
        if (!IndexBytes)
        {
            return makeCorruptError(ArtifactPath, "section index byte length overflow", Section);
        }
        const auto IndexEnd = checkedAddU64(Sec.IndexOffset, *IndexBytes, "section index end", ArtifactPath);
        if (!IndexEnd || Sec.IndexOffset < Sec.Offset || *IndexEnd > SecEnd)
        {
            return makeCorruptError(ArtifactPath, "section record index lies outside section bounds", Section);
        }

        const std::uint64_t PayloadRegionLen = Sec.IndexOffset - Sec.Offset;
        std::vector<RecordEntry> Parsed;
        Parsed.reserve(Sec.RecordCount);
        std::vector<std::pair<std::uint64_t, std::uint64_t>> RecordIntervals;
        RecordIntervals.reserve(Sec.RecordCount);

        if (Sec.RecordCount > 0U)
        {
            if (*IndexBytes > static_cast<std::uint64_t>(std::numeric_limits<std::size_t>::max()))
            {
                MetaError IoErr;
                IoErr.Kind = MetaErrorKind::Io;
                IoErr.IoStage = MetaIoStage::Read;
                IoErr.ArtifactPath = ArtifactPath;
                IoErr.Section = Section;
                IoErr.Message = "section index exceeds host memory capacity";
                return IoErr;
            }
            std::vector<std::uint8_t> IndexRaw(static_cast<std::size_t>(*IndexBytes));
            if (auto Status = Storage->read(Sec.IndexOffset, IndexRaw); !Status)
            {
                auto Err = std::move(Status.error());
                if (Err.ArtifactPath.empty())
                {
                    Err.ArtifactPath = ArtifactPath;
                }
                Err.Section = Section;
                return Err;
            }
            RecordPayloadReader Ir(IndexRaw);
            for (std::uint32_t R = 0U; R < Sec.RecordCount; ++R)
            {
                RecordEntry Rec;
                std::uint16_t RawKind = 0U;
                if (!Ir.readU16LE(RawKind) || !Ir.readU16LE(Rec.RecordFlags) || !Ir.readU32LE(Rec.Size) || !Ir.readU64LE(Rec.OffsetInSection))
                {
                    return makeCorruptError(ArtifactPath, "failed to decode record index entry", Section, R);
                }
                Rec.RecordKind = static_cast<MetaRecordKind>(RawKind);
                if (Rec.RecordFlags != 0U)
                {
                    return makeCorruptError(ArtifactPath, "non-zero RecordFlags in v1 section index", Section, R);
                }
                if (!isRecordKindAllowedInSection(Section, Rec.RecordKind))
                {
                    return makeCorruptError(ArtifactPath, "disallowed record kind " + std::to_string(RawKind) + " in section '" + std::string(sectionName(Section)) + "'", Section, R);
                }
                const std::uint64_t GateMask = requiredFeatureMaskForRecordKind(Rec.RecordKind);
                if ((Header.RequiredFeatures & GateMask) != GateMask)
                {
                    return makeCorruptError(ArtifactPath, "record kind '" + std::string(recordKindName(Rec.RecordKind)) + "' requires feature bits not enabled in header RequiredFeatures", Section, R);
                }
                const auto RecEnd = checkedAddU64(Rec.OffsetInSection, Rec.Size, "record end offset", ArtifactPath);
                if (!RecEnd || *RecEnd > PayloadRegionLen)
                {
                    return makeCorruptError(ArtifactPath, "record payload range lies outside section payload region", Section, R, Rec.OffsetInSection);
                }
                if (Rec.Size > 0U)
                {
                    RecordIntervals.emplace_back(Rec.OffsetInSection, *RecEnd);
                }
                Parsed.push_back(Rec);
            }
            if (!checkDisjointIntervals(RecordIntervals))
            {
                return makeCorruptError(ArtifactPath, "overlapping record payload intervals in section '" + std::string(sectionName(Section)) + "'", Section);
            }
        }

        SectionIndices[Slot] = std::move(Parsed);
        SectionValidated[Slot] = true;
        return std::nullopt;
    }

    std::expected<void, MetaError> InkMetaContainerReader::validateAllSectionIndices() const
    {
        for (const SectionEntry& Sec : AllDirectoryEntries)
        {
            if (isKnownSection(Sec.Kind))
            {
                if (auto Err = ensureSectionIndexValidated(Sec.Kind))
                {
                    return std::unexpected(std::move(*Err));
                }
            }
        }
        return {};
    }

    std::expected<RecordEntry, MetaError> InkMetaContainerReader::lookupValidatedRecord(LocalRef Ref) const
    {
        if (!Ref.isValid())
        {
            return std::unexpected(makePayloadError(ArtifactPath, "invalid or null LocalRef", Ref.SectionKind, Ref.RecordIndex));
        }
        if (auto Err = ensureSectionIndexValidated(Ref.SectionKind))
        {
            return std::unexpected(std::move(*Err));
        }
        const std::size_t Slot = static_cast<std::size_t>(Ref.SectionKind);
        std::lock_guard<std::mutex> Lock(ValidationMutex);
        const auto& Entries = SectionIndices[Slot];
        if (Ref.RecordIndex >= Entries.size())
        {
            return std::unexpected(makePayloadError(ArtifactPath, "record index out of range", Ref.SectionKind, Ref.RecordIndex));
        }
        return Entries[Ref.RecordIndex];
    }

    std::expected<MetaRecordKind, MetaError> InkMetaContainerReader::recordKind(LocalRef Ref) const
    {
        auto Rec = lookupValidatedRecord(Ref);
        if (!Rec)
        {
            return std::unexpected(std::move(Rec.error()));
        }
        return Rec->RecordKind;
    }

    std::expected<FrozenByteView, MetaError> InkMetaContainerReader::recordView(LocalRef Ref, MetaRecordKind ExpectedKind) const
    {
        auto Rec = lookupValidatedRecord(Ref);
        if (!Rec)
        {
            return std::unexpected(std::move(Rec.error()));
        }
        if (Rec->RecordKind != ExpectedKind)
        {
            return std::unexpected(makePayloadError(ArtifactPath, "record kind mismatch: expected '" + std::string(recordKindName(ExpectedKind)) + "', found '" + std::string(recordKindName(Rec->RecordKind)) + "'", Ref.SectionKind, Ref.RecordIndex, Rec->OffsetInSection));
        }
        const SectionEntry& Sec = Directory[static_cast<std::size_t>(Ref.SectionKind)];
        return makeSubrangeFrozenBytes(Storage, Sec.Offset + Rec->OffsetInSection, Rec->Size);
    }

    std::expected<RecordPayloadReader, MetaError> InkMetaContainerReader::readRecord(LocalRef Ref, MetaRecordKind ExpectedKind) const
    {
        auto View = recordView(Ref, ExpectedKind);
        if (!View)
        {
            return std::unexpected(std::move(View.error()));
        }
        auto Bytes = readAllFrozenBytes(**View);
        if (!Bytes)
        {
            auto Err = std::move(Bytes.error());
            if (Err.ArtifactPath.empty())
            {
                Err.ArtifactPath = ArtifactPath;
            }
            Err.Section = Ref.SectionKind;
            Err.RecordIndex = Ref.RecordIndex;
            return std::unexpected(std::move(Err));
        }
        return RecordPayloadReader(std::make_shared<const std::vector<std::uint8_t>>(std::move(*Bytes)));
    }
} // namespace ink::inkmeta
