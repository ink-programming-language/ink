#ifndef INK_INKMETA_META_FORMAT_H
#define INK_INKMETA_META_FORMAT_H

#include "ink/core/diagnostic/diagnostic.h"
#include "ink/core/support/sha256.h"
#include "ink/core/support/symbol_format.h"
#include "ink/inkmeta/format_generated.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace ink::inkmeta
{
    inline constexpr std::uint64_t CurrentSemanticFeatures = currentRequiredMask();
    inline constexpr std::uint64_t SupportedFeatures = CurrentSemanticFeatures;
    inline constexpr std::string_view CurrentSemanticsVer = "ink-sema-2026-12-23.5";
    inline constexpr std::uint32_t CurrentInkCallAbiVersion = 3U;
    inline constexpr std::uint32_t CurrentTableAbiVer = 1U;
    inline constexpr std::uint32_t CurrentTypeKeyVer = core::symbol::TypeKeyVersion;
    inline constexpr std::uint64_t MaxRawByteBlobSize = 4'294'967'290ULL;
    inline constexpr std::uint16_t SectionFlagRequired = 1U << 0U;
    inline constexpr std::size_t FileHeaderByteSize = 64U;
    inline constexpr std::size_t SectionEntryByteSize = 32U;
    inline constexpr std::size_t RecordEntryByteSize = 16U;
    inline constexpr std::size_t LocalRefByteSize = 6U;

    enum class AtomTag : std::uint8_t
    {
        Null = 0x00U,
        Bool = 0x01U,
        Unsigned = 0x02U,
        Signed = 0x03U,
        Enum = 0x04U,
        Name = 0x05U,
        Blob = 0x06U,
        TokenOrigin = 0x07U,
        NodeOrdinal = 0x08U,
        EntityRef = 0x09U,
        CanonicalType = 0x0AU,
        InstanceTypeRef = 0x0BU,
        Value = 0x0CU,
        QuoteTemplate = 0x0DU,
        FragmentRef = 0x0EU,
        HygieneContext = 0x0FU,
        Sequence = 0x10U,
        Record = 0x11U,
        Substitution = 0x12U,
        SourceFile = 0x13U,
        RawContractBytes = 0x14U,
    };

    struct FileHeader
    {
            std::array<char, 8> Magic = {'I', 'N', 'K', 'M', 'E', 'T', 'A', '\0'};
            std::uint16_t FormatMajor = SupportedFormatMajor;
            std::uint16_t FormatMinor = currentFormatMinor();
            std::uint16_t HeaderSize = static_cast<std::uint16_t>(FileHeaderByteSize);
            std::uint16_t SectionCount = 0;
            std::uint64_t RequiredFeatures = CurrentSemanticFeatures;
            std::uint64_t OptionalFeatures = 0;
            std::uint64_t FileSize = 0;
            std::uint64_t DirectoryOffset = 0;
            std::uint64_t PayloadHash64 = 0;
            std::uint64_t Reserved = 0;
    };

    struct SectionEntry
    {
            MetaSectionKind Kind = MetaSectionKind::None;
            std::uint16_t Flags = 0;
            std::uint32_t RecordCount = 0;
            std::uint64_t Offset = 0;
            std::uint64_t Size = 0;
            std::uint64_t IndexOffset = 0;
    };

    struct RecordEntry
    {
            MetaRecordKind RecordKind = MetaRecordKind::Invalid;
            std::uint16_t RecordFlags = 0;
            std::uint32_t Size = 0;
            std::uint64_t OffsetInSection = 0;
    };

    struct LocalRef
    {
            MetaSectionKind SectionKind = MetaSectionKind::None;
            std::uint32_t RecordIndex = 0;

            constexpr bool operator==(const LocalRef&) const noexcept = default;

            static constexpr LocalRef null() noexcept
            {
                return {MetaSectionKind::None, 0U};
            }

            constexpr bool isNull() const noexcept
            {
                return SectionKind == MetaSectionKind::None && RecordIndex == 0U;
            }

            constexpr bool isValid() const noexcept
            {
                return isKnownSection(SectionKind);
            }

            constexpr bool isWellFormed() const noexcept
            {
                return isNull() || isValid();
            }
    };

    struct LocalRefHash
    {
            std::size_t operator()(const LocalRef& Ref) const noexcept
            {
                return (static_cast<std::size_t>(static_cast<std::uint16_t>(Ref.SectionKind)) << 32U) ^ static_cast<std::size_t>(Ref.RecordIndex);
            }
    };

    enum class MetaErrorKind : std::uint8_t
    {
        ContainerCorrupted,     // INK-M0001
        InvalidRecordPayload,   // INK-M0002
        IncompatibleDependency, // INK-M0003
        CapacityExceeded,       // INK-M0004
        Io,                     // Caller selects driver/workspace I/O diagnostic
    };

    enum class MetaIoStage : std::uint8_t
    {
        OpenInput,
        AcquireReadLease,
        Read,
        AcquirePublicationLock,
        ReserveOutput,
        Write,
        Flush,
        Replace,
        Reclaim,
    };

    struct MetaError
    {
            MetaErrorKind Kind = MetaErrorKind::ContainerCorrupted;
            std::string Message;
            std::string ArtifactPath;
            std::optional<MetaIoStage> IoStage;
            std::error_code NativeError;
            MetaSectionKind Section = MetaSectionKind::None;
            std::uint32_t RecordIndex = 0xFFFF'FFFFU;
            std::uint64_t ByteOffset = 0;
    };

    enum class MetaIoDeliveryContext : std::uint8_t
    {
        DriverInput,
        Publication,
        WorkspaceCache,
    };

    core::Diagnostic metaErrorToDiagnostic(const MetaError& Error, std::string_view PackageContext = {}, MetaIoDeliveryContext IoContext = MetaIoDeliveryContext::DriverInput);

    class FrozenBytes
    {
        public:
            virtual ~FrozenBytes() = default;
            virtual std::uint64_t size() const noexcept = 0;
            virtual std::expected<void, MetaError> read(std::uint64_t Offset, std::span<std::uint8_t> Destination) const = 0;
    };

    using FrozenByteView = std::shared_ptr<const FrozenBytes>;

    FrozenByteView makeMemoryFrozenBytes(std::vector<std::uint8_t> Bytes);
    FrozenByteView makeMemoryFrozenBytes(std::shared_ptr<const std::vector<std::uint8_t>> Bytes);
    FrozenByteView makeSegmentedFrozenBytes(std::vector<FrozenByteView> Segments);
    FrozenByteView makeSubrangeFrozenBytes(FrozenByteView Base, std::uint64_t Offset, std::uint64_t Length);
    std::expected<FrozenByteView, MetaError> openFileFrozenBytes(std::string_view FilePath);
    std::expected<std::vector<std::uint8_t>, MetaError> readAllFrozenBytes(const FrozenBytes& View, std::size_t MaxBytes = 512ULL * 1024ULL * 1024ULL);
    std::expected<core::Sha256Digest, MetaError> hashFrozenBytes(const FrozenBytes& View);
    std::expected<void, MetaError> writeFrozenBytesAtomically(const FrozenBytes& View, std::string_view FinalPath);

    bool isValidUtf8Bytes(std::span<const std::uint8_t> Data) noexcept;
    std::size_t encodedUleb128Size(std::uint64_t Value) noexcept;
    std::size_t encodedSleb128Size(std::int64_t Value) noexcept;

    class RecordPayloadWriter final
    {
        public:
            RecordPayloadWriter() = default;

            void writeBool(bool Value);
            void writeU8(std::uint8_t Value);
            void writeU16LE(std::uint16_t Value);
            void writeU32LE(std::uint32_t Value);
            void writeU64LE(std::uint64_t Value);
            void writeULEB128(std::uint64_t Value);
            void writeULEB32(std::uint32_t Value);
            void writeSLEB128(std::int64_t Value);
            void writeLocalRef(LocalRef Ref);
            void writeUuid(std::span<const std::uint8_t, 16> Uuid);
            void writeSha256(const core::Sha256Digest& Digest);
            void writeBytes(std::span<const std::uint8_t> Data);
            void writeFramedBytes(std::span<const std::uint8_t> Data);
            void writeFramedString(std::string_view Text);

            std::span<const std::uint8_t> bytes() const noexcept;
            std::vector<std::uint8_t> takeBytes() noexcept;
            void clear() noexcept;

        private:
            std::vector<std::uint8_t> Buffer;
    };

    class RecordPayloadReader final
    {
        public:
            explicit RecordPayloadReader(std::span<const std::uint8_t> Slice) noexcept;
            explicit RecordPayloadReader(std::shared_ptr<const std::vector<std::uint8_t>> Owned) noexcept;

            bool readBool(bool& OutValue) noexcept;
            bool readU8(std::uint8_t& OutValue) noexcept;
            bool readU16LE(std::uint16_t& OutValue) noexcept;
            bool readU32LE(std::uint32_t& OutValue) noexcept;
            bool readU64LE(std::uint64_t& OutValue) noexcept;
            bool readULEB128(std::uint64_t& OutValue) noexcept;
            bool readULEB32(std::uint32_t& OutValue) noexcept;
            bool readBoundedCount(std::uint32_t& OutCount, std::size_t MinBytesPerElement = 1U) noexcept;
            bool readSLEB128(std::int64_t& OutValue) noexcept;
            bool readLocalRef(LocalRef& OutRef) noexcept;
            bool readUuid(std::array<std::uint8_t, 16>& OutUuid) noexcept;
            bool readSha256(core::Sha256Digest& OutDigest) noexcept;
            bool readBytes(std::size_t Count, std::span<const std::uint8_t>& OutSlice) noexcept;
            bool readFramedBytes(std::span<const std::uint8_t>& OutSlice) noexcept;
            bool readFramedString(std::string& OutText);
            std::size_t cursor() const noexcept;
            std::size_t remaining() const noexcept;
            bool atEnd() const noexcept;

        private:
            std::shared_ptr<const std::vector<std::uint8_t>> Owner;
            std::span<const std::uint8_t> Data;
            std::size_t Cursor = 0;
    };

    // Capacity precheck helpers for Stage 6.1 synthetic boundary validation.
    struct BlobSplitPlan
    {
            bool IsChunked = false;
            std::uint64_t ChunkCount = 0;
            std::uint64_t LastChunkBytes = 0;
    };

    std::expected<BlobSplitPlan, MetaError> planBlobStorage(std::uint64_t ByteLength, std::string_view ArtifactPath = {});
    std::expected<std::uint64_t, MetaError> checkedAddU64(std::uint64_t Left, std::uint64_t Right, std::string_view Context, std::string_view ArtifactPath = {});
    std::expected<std::uint64_t, MetaError> checkedMulU64(std::uint64_t Left, std::uint64_t Right, std::string_view Context, std::string_view ArtifactPath = {});
} // namespace ink::inkmeta

#endif
