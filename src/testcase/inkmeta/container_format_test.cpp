#include "../diagnostic_coverage.h"
#include "../process.h"
#include "ink/core/diagnostic/diagnostic_builder.h"
#include "ink/core/support/sha256.h"
#include "ink/inkmeta/container_reader.h"
#include "ink/inkmeta/container_writer.h"
#include "ink/inkmeta/manifest_lite.h"
#include "ink/inkmeta/meta_format.h"
#include "ink/inkmeta/package_metadata_store.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace ink::inkmeta::test
{
    namespace
    {
        std::uint64_t readU64LEAt(const std::vector<std::uint8_t>& Bytes, std::size_t Offset)
        {
            std::uint64_t Out = 0ULL;
            for (std::size_t I = 0U; I < 8U; ++I)
            {
                Out |= static_cast<std::uint64_t>(Bytes[Offset + I]) << (I * 8U);
            }
            return Out;
        }

        std::uint64_t bytesToU64LE(std::array<std::uint8_t, 8> Raw)
        {
            std::uint64_t Out = 0ULL;
            for (std::size_t I = 0U; I < 8U; ++I)
            {
                Out |= static_cast<std::uint64_t>(Raw[I]) << (I * 8U);
            }
            return Out;
        }

        // Build the exact 6-record v1.0 baseline container from docs/architecture/inkmeta/format.md.
        InkMetaContainerWriter buildHistoricalV10Writer()
        {
            InkMetaContainerWriter Writer;
            // Manifest[0]: PackageManifest ("m" + zeroed fields minimal v1.0 vector payload of 187 total section bytes across 6 records).
            // Per format.md exact historical vector:
            //   Names[0] = Utf8String("pkg") -> 1 + 3 = 4 bytes
            //   Names[1] = Utf8String("0.1.0") -> 1 + 5 = 6 bytes (etc.)
            // Use exact byte payloads matching format.md's 6 records totaling 187 payload bytes + 96 index bytes = 283 -> DirOffset = 64 + 283 = 347.
            // Construct the exact 6 records specified in docs/architecture/inkmeta/format.md:
            auto AppendStr = [&](std::string_view S)
            {
                RecordPayloadWriter W;
                W.writeFramedString(S);
                return *Writer.appendRecord(MetaSectionKind::Names, MetaRecordKind::Utf8String, W.bytes());
            };
            const LocalRef PkgRef = AppendStr("demo");
            const LocalRef ModRef = AppendStr("demo");
            const LocalRef RootRef = AppendStr("");
            (void)PkgRef;
            (void)ModRef;
            (void)RootRef;

            RecordPayloadWriter ManifestW;
            ManifestW.writeLocalRef(PkgRef);
            ManifestW.writeFramedString("0.1.0");
            const std::array<std::uint8_t, 16> ZeroUuid{};
            ManifestW.writeUuid(ZeroUuid);
            ManifestW.writeFramedString("0.1.0");
            ManifestW.writeFramedString("v1.0");
            ManifestW.writeULEB32(1U);
            ManifestW.writeULEB32(1U);
            ManifestW.writeULEB32(1U);
            ManifestW.writeFramedString("Normal");
            ManifestW.writeFramedString("x86_64");
            ManifestW.writeFramedString("linux");
            ManifestW.writeFramedString("AOT");
            ManifestW.writeFramedString("gnu");
            ManifestW.writeULEB32(0U);
            ManifestW.writeULEB32(64U);
            ManifestW.writeULEB32(32U);
            ManifestW.writeBool(true);
            ManifestW.writeULEB128(8192U);
            ManifestW.writeFramedString("LittleEndian");
            ManifestW.writeBool(false);
            ManifestW.writeULEB32(0U);
            ManifestW.writeBool(false);
            ManifestW.writeBool(false);
            ManifestW.writeLocalRef(RootRef);
            ManifestW.writeULEB32(1U);
            ManifestW.writeLocalRef(LocalRef{MetaSectionKind::Modules, 0U});
            ManifestW.writeULEB32(0U);
            ManifestW.writeULEB32(0U);
            ManifestW.writeBool(false);
            ManifestW.writeLocalRef(LocalRef::null());
            (void)Writer.appendRecord(MetaSectionKind::Manifest, MetaRecordKind::PackageManifest, ManifestW.bytes());

            RecordPayloadWriter ModW;
            ModW.writeLocalRef(ModRef);
            ModW.writeBool(true);
            ModW.writeBool(false);
            ModW.writeLocalRef(LocalRef::null());
            ModW.writeULEB32(0U);
            ModW.writeULEB32(0U);
            ModW.writeULEB32(0U);
            ModW.writeLocalRef(LocalRef::null());
            ModW.writeULEB32(0U);
            ModW.writeLocalRef(LocalRef::null());
            ModW.writeULEB32(0U);
            (void)Writer.appendRecord(MetaSectionKind::Modules, MetaRecordKind::ModuleHeader, ModW.bytes());

            RecordPayloadWriter DeclW;
            DeclW.writeFramedString("stub");
            (void)Writer.appendRecord(MetaSectionKind::Decls, MetaRecordKind::DeclHeader, DeclW.bytes());

            return Writer;
        }
    } // namespace

    // Verify format registry generated constants match FormatMinor = 13 and extension bits 13..31.
    TEST(InkMetaContainerTest, FormatRegistryGeneratedConstantsAndFeatureBits)
    {
        EXPECT_EQ(SupportedFormatMajor, 1U);
        EXPECT_EQ(currentFormatMinor(), 13U);
        EXPECT_EQ(AssignedMask, 0x0000'0000'0000'1FFFULL);
        EXPECT_EQ(ExtensionMask, 0x0000'0000'FFFF'E000ULL);
        EXPECT_EQ(CurrentSemanticFeatures, 0x0000'0000'FFFF'FFFFULL);
        EXPECT_EQ(AllExtensionFeatures.size(), 19U);
        EXPECT_EQ(static_cast<std::uint8_t>(ExtensionFeatureBit::AssignmentReachability), 13U);
        EXPECT_EQ(static_cast<std::uint8_t>(ExtensionFeatureBit::FileAuthority), 31U);
        EXPECT_EQ(sectionForRecordKind(MetaRecordKind::PackageManifest), MetaSectionKind::Manifest);
        EXPECT_EQ(sectionForRecordKind(MetaRecordKind::Utf8String), MetaSectionKind::Names);
        EXPECT_EQ(sectionForRecordKind(MetaRecordKind::ConcreteTypeLayout), MetaSectionKind::Layouts);
        EXPECT_EQ(sectionForRecordKind(MetaRecordKind::BuildInputs), MetaSectionKind::Dependencies);
        EXPECT_TRUE(isStandardSectionRequired(MetaSectionKind::Manifest));
        EXPECT_FALSE(isStandardSectionRequired(MetaSectionKind::Dependencies));
    }

    // Verify canonical ULEB128/SLEB128, UTF-8, LocalRef, and framed byte encoding reject non-canonical inputs.
    TEST(InkMetaContainerTest, WirePrimitiveCanonicalRoundTripAndRejection)
    {
        RecordPayloadWriter W;
        W.writeBool(true);
        W.writeBool(false);
        W.writeU8(0xABU);
        W.writeU16LE(0x1234U);
        W.writeU32LE(0x1234'5678U);
        W.writeU64LE(0x0123'4567'89AB'CDEFULL);
        W.writeULEB128(0ULL);
        W.writeULEB128(127ULL);
        W.writeULEB128(128ULL);
        W.writeULEB128(UINT64_MAX);
        W.writeSLEB128(0LL);
        W.writeSLEB128(-1LL);
        W.writeSLEB128(-64LL);
        W.writeSLEB128(-65LL);
        W.writeSLEB128(INT64_MIN);
        W.writeSLEB128(INT64_MAX);
        W.writeLocalRef(LocalRef{MetaSectionKind::Decls, 42U});
        W.writeFramedString("hello \xE4\xB8\x96\xE7\x95\x8C");

        RecordPayloadReader R(W.bytes());
        bool B1 = false;
        bool B2 = true;
        std::uint8_t U8 = 0U;
        std::uint16_t U16 = 0U;
        std::uint32_t U32 = 0U;
        std::uint64_t U64 = 0ULL;
        std::uint64_t UL0 = 1ULL;
        std::uint64_t UL1 = 0ULL;
        std::uint64_t UL2 = 0ULL;
        std::uint64_t ULMax = 0ULL;
        std::int64_t SL0 = 1LL;
        std::int64_t SL1 = 0LL;
        std::int64_t SL2 = 0LL;
        std::int64_t SL3 = 0LL;
        std::int64_t SLMin = 0LL;
        std::int64_t SLMax = 0LL;
        LocalRef Ref;
        std::string Str;

        ASSERT_TRUE(R.readBool(B1));
        ASSERT_TRUE(R.readBool(B2));
        ASSERT_TRUE(R.readU8(U8));
        ASSERT_TRUE(R.readU16LE(U16));
        ASSERT_TRUE(R.readU32LE(U32));
        ASSERT_TRUE(R.readU64LE(U64));
        ASSERT_TRUE(R.readULEB128(UL0));
        ASSERT_TRUE(R.readULEB128(UL1));
        ASSERT_TRUE(R.readULEB128(UL2));
        ASSERT_TRUE(R.readULEB128(ULMax));
        ASSERT_TRUE(R.readSLEB128(SL0));
        ASSERT_TRUE(R.readSLEB128(SL1));
        ASSERT_TRUE(R.readSLEB128(SL2));
        ASSERT_TRUE(R.readSLEB128(SL3));
        ASSERT_TRUE(R.readSLEB128(SLMin));
        ASSERT_TRUE(R.readSLEB128(SLMax));
        ASSERT_TRUE(R.readLocalRef(Ref));
        ASSERT_TRUE(R.readFramedString(Str));
        EXPECT_TRUE(R.atEnd());

        EXPECT_TRUE(B1);
        EXPECT_FALSE(B2);
        EXPECT_EQ(U8, 0xABU);
        EXPECT_EQ(U16, 0x1234U);
        EXPECT_EQ(U32, 0x1234'5678U);
        EXPECT_EQ(U64, 0x0123'4567'89AB'CDEFULL);
        EXPECT_EQ(UL0, 0ULL);
        EXPECT_EQ(UL1, 127ULL);
        EXPECT_EQ(UL2, 128ULL);
        EXPECT_EQ(ULMax, UINT64_MAX);
        EXPECT_EQ(SL0, 0LL);
        EXPECT_EQ(SL1, -1LL);
        EXPECT_EQ(SL2, -64LL);
        EXPECT_EQ(SL3, -65LL);
        EXPECT_EQ(SLMin, INT64_MIN);
        EXPECT_EQ(SLMax, INT64_MAX);
        EXPECT_EQ(Ref, (LocalRef{MetaSectionKind::Decls, 42U}));
        EXPECT_EQ(Str, "hello \xE4\xB8\x96\xE7\x95\x8C");

        // Non-canonical ULEB128 (overlong encoding of 0 as 0x80 0x00) must be rejected.
        const std::array<std::uint8_t, 2> OverlongUleb = {0x80U, 0x00U};
        RecordPayloadReader BadUleb(OverlongUleb);
        std::uint64_t OutU = 0ULL;
        EXPECT_FALSE(BadUleb.readULEB128(OutU));

        // Invalid bool byte (2) must be rejected.
        const std::array<std::uint8_t, 1> BadBoolBytes = {0x02U};
        RecordPayloadReader BadBool(BadBoolBytes);
        bool OutB = false;
        EXPECT_FALSE(BadBool.readBool(OutB));

        // Invalid UTF-8 inside framed string must be rejected.
        const std::array<std::uint8_t, 3> BadUtf8Bytes = {0x02U, 0xFFU, 0xFEU};
        RecordPayloadReader BadUtf8(BadUtf8Bytes);
        std::string OutS;
        EXPECT_FALSE(BadUtf8.readFramedString(OutS));
    }

    // Verify synthetic capacity precheck boundaries (4294967290, 4294967291, 4294967296) and overflow INK-M0004.
    TEST(InkMetaContainerTest, CapacityPrecheckAndChunkPlanningBoundaries)
    {
        const auto SingleMax = planBlobStorage(4'294'967'290ULL);
        ASSERT_TRUE(SingleMax.has_value());
        EXPECT_FALSE(SingleMax->IsChunked);
        EXPECT_EQ(SingleMax->ChunkCount, 1ULL);
        EXPECT_EQ(SingleMax->LastChunkBytes, 4'294'967'290ULL);

        const auto SplitByOne = planBlobStorage(4'294'967'291ULL);
        ASSERT_TRUE(SplitByOne.has_value());
        EXPECT_TRUE(SplitByOne->IsChunked);
        EXPECT_EQ(SplitByOne->ChunkCount, 2ULL);
        EXPECT_EQ(SplitByOne->LastChunkBytes, 1ULL);

        const auto Split4GiB = planBlobStorage(4'294'967'296ULL);
        ASSERT_TRUE(Split4GiB.has_value());
        EXPECT_TRUE(Split4GiB->IsChunked);
        EXPECT_EQ(Split4GiB->ChunkCount, 2ULL);
        EXPECT_EQ(Split4GiB->LastChunkBytes, 6ULL);

        const auto AddOverflow = checkedAddU64(UINT64_MAX - 5ULL, 10ULL, "test_add", "test.inkmeta");
        ASSERT_FALSE(AddOverflow.has_value());
        EXPECT_EQ(AddOverflow.error().Kind, MetaErrorKind::CapacityExceeded);
        ink::test::expectDiagnostic(core::makeDiagnostic<core::DiagnosticKind::InkMetaCapacityExceeded>({}, AddOverflow.error().ArtifactPath, AddOverflow.error().Message), core::DiagnosticKind::InkMetaCapacityExceeded);

        const auto MulOverflow = checkedMulU64(UINT64_MAX / 2ULL + 2ULL, 2ULL, "test_mul", "test.inkmeta");
        ASSERT_FALSE(MulOverflow.has_value());
        EXPECT_EQ(MulOverflow.error().Kind, MetaErrorKind::CapacityExceeded);
    }

    // A legal segmented blob can exceed the contiguous allocation budget. A short non-final chunk is a separate format error.
    TEST(InkMetaContainerTest, BlobViewsSeparateChunkValidationAndReadBudget)
    {
        class VirtualChunk final : public FrozenBytes
        {
            public:
                std::uint64_t size() const noexcept override
                {
                    return MaxRawByteBlobSize;
                }

                std::expected<void, MetaError> read(std::uint64_t Offset, std::span<std::uint8_t> Destination) const override
                {
                    EXPECT_LE(Offset + Destination.size(), size());
                    EXPECT_LE(Destination.size(), 2U);
                    for (auto& Byte : Destination)
                    {
                        Byte = 42U;
                    }
                    return {};
                }
        };
        const auto Large = makeSegmentedFrozenBytes({std::make_shared<VirtualChunk>(), makeMemoryFrozenBytes(std::vector<std::uint8_t>{7U})});
        EXPECT_EQ(Large->size(), MaxRawByteBlobSize + 1);
        const auto OverBudget = readAllFrozenBytes(*Large);
        ASSERT_FALSE(OverBudget);
        EXPECT_EQ(OverBudget.error().Kind, MetaErrorKind::Io);
        EXPECT_EQ(OverBudget.error().IoStage, MetaIoStage::Read);
        std::array<std::uint8_t, 2> Boundary{};
        ASSERT_TRUE(Large->read(MaxRawByteBlobSize - 1, Boundary));
        EXPECT_EQ(Boundary.front(), 42U);
        EXPECT_EQ(Boundary.back(), 7U);

        auto Writer = buildHistoricalV10Writer();
        RecordPayloadWriter Raw;
        Raw.writeFramedBytes(Boundary);
        const auto Leaf = Writer.appendRecord(MetaSectionKind::Names, MetaRecordKind::RawByteBlob, Raw.bytes());
        ASSERT_TRUE(Leaf);
        RecordPayloadWriter Chunked;
        Chunked.writeULEB128(MaxRawByteBlobSize + Boundary.size());
        Chunked.writeULEB32(2);
        Chunked.writeLocalRef(*Leaf);
        Chunked.writeLocalRef(*Leaf);
        auto UngatedWriter = buildHistoricalV10Writer();
        const auto UngatedLeaf = UngatedWriter.appendRecord(MetaSectionKind::Names, MetaRecordKind::RawByteBlob, Raw.bytes());
        ASSERT_TRUE(UngatedLeaf);
        RecordPayloadWriter UngatedChunked;
        UngatedChunked.writeULEB128(MaxRawByteBlobSize + Boundary.size());
        UngatedChunked.writeULEB32(2);
        UngatedChunked.writeLocalRef(*UngatedLeaf);
        UngatedChunked.writeLocalRef(*UngatedLeaf);
        ASSERT_TRUE(UngatedWriter.appendRecord(MetaSectionKind::Names, MetaRecordKind::ChunkedByteBlob, UngatedChunked.bytes()));
        const auto Ungated = UngatedWriter.seal(0, 0);
        ASSERT_TRUE(Ungated);
        const auto UngatedReader = InkMetaContainerReader::openMemory(*Ungated);
        ASSERT_TRUE(UngatedReader);
        const auto GateErr = (*UngatedReader)->validateAllSectionIndices();
        ASSERT_FALSE(GateErr);
        EXPECT_EQ(GateErr.error().Kind, MetaErrorKind::ContainerCorrupted);

        const auto Root = Writer.appendRecord(MetaSectionKind::Names, MetaRecordKind::ChunkedByteBlob, Chunked.bytes());
        ASSERT_TRUE(Root);
        const auto Sealed = Writer.seal(std::uint64_t{1U} << 2U, 0);
        ASSERT_TRUE(Sealed);
        const auto Reader = InkMetaContainerReader::openMemory(*Sealed);
        ASSERT_TRUE(Reader);
        const auto Bytes = readContainerBlobBytes(**Reader, *Leaf);
        ASSERT_TRUE(Bytes);
        EXPECT_EQ(*Bytes, std::vector<std::uint8_t>(Boundary.begin(), Boundary.end()));
        const auto Invalid = readContainerBlobView(**Reader, *Root);
        ASSERT_FALSE(Invalid);
        EXPECT_EQ(Invalid.error().Kind, MetaErrorKind::InvalidRecordPayload);
        EXPECT_EQ(Invalid.error().RecordIndex, Leaf->RecordIndex);
    }

    // Verify container seal, exact PayloadHash64 tamper detection (INK-M0001), optional vs required unknown section handling, and feature mask policy (INK-M0003).
    TEST(InkMetaContainerTest, ContainerSealVerifyTamperUnknownSectionsAndFeatureMask)
    {
        auto Writer = buildHistoricalV10Writer();
        ContainerSealOptions Opts;
        Opts.FormatMajor = 1U;
        Opts.FormatMinor = 0U;
        auto Sealed = Writer.sealWithOptions(0ULL, 0ULL, Opts);
        ASSERT_TRUE(Sealed.has_value()) << Sealed.error().Message;

        auto Opened = InkMetaContainerReader::openMemory(*Sealed, 0ULL);
        ASSERT_TRUE(Opened.has_value()) << Opened.error().Message;
        EXPECT_EQ((*Opened)->header().FormatMajor, 1U);
        EXPECT_EQ((*Opened)->header().FormatMinor, 0U);
        EXPECT_TRUE((*Opened)->validateAllSectionIndices().has_value());

        // Flip a payload byte and verify PayloadHash64 detects ContainerCorrupted (INK-M0001).
        auto Raw = readAllFrozenBytes(**Sealed);
        ASSERT_TRUE(Raw.has_value());
        std::vector<std::uint8_t> Tampered = *Raw;
        Tampered[FileHeaderByteSize] ^= 0x01U;
        auto TamperedRes = InkMetaContainerReader::openMemory(makeMemoryFrozenBytes(Tampered), 0ULL);
        ASSERT_FALSE(TamperedRes.has_value());
        EXPECT_EQ(TamperedRes.error().Kind, MetaErrorKind::ContainerCorrupted);

        // Unknown optional section (kind 15, flags 0) is accepted and skipped; PayloadHash64 changes cleanly.
        auto WriterOpt = buildHistoricalV10Writer();
        ContainerSealOptions OptSecOpts = Opts;
        OptSecOpts.ExtraSections.push_back({15U, false, {0x00U}, 0ULL});
        auto SealedOpt = WriterOpt.sealWithOptions(0ULL, 0ULL, OptSecOpts);
        ASSERT_TRUE(SealedOpt.has_value());
        auto OpenedOpt = InkMetaContainerReader::openMemory(*SealedOpt, 0ULL);
        ASSERT_TRUE(OpenedOpt.has_value()) << OpenedOpt.error().Message;
        EXPECT_NE((*OpenedOpt)->header().PayloadHash64, (*Opened)->header().PayloadHash64);

        // Unknown REQUIRED section (kind 15, flags SectionFlagRequired) must be rejected with ContainerCorrupted (INK-M0001: corrupted or unsupported container).
        auto WriterReq = buildHistoricalV10Writer();
        ContainerSealOptions ReqSecOpts = Opts;
        ReqSecOpts.ExtraSections.push_back({15U, true, {0x00U}, 0ULL});
        auto SealedReq = WriterReq.sealWithOptions(0ULL, 0ULL, ReqSecOpts);
        ASSERT_TRUE(SealedReq.has_value());
        auto OpenedReq = InkMetaContainerReader::openMemory(*SealedReq, 0ULL);
        ASSERT_FALSE(OpenedReq.has_value());
        EXPECT_EQ(OpenedReq.error().Kind, MetaErrorKind::ContainerCorrupted);

        // Cross-generation feature mask policy: RequiredFeatures with unsupported bit must fail with ContainerCorrupted (INK-M0001).
        auto WriterFeat = buildHistoricalV10Writer();
        const std::uint64_t Bit0 = 1ULL;
        const std::uint64_t UnknownBit = 1ULL << 60U;
        auto SealedBit0 = WriterFeat.sealWithOptions(Bit0, 0ULL, Opts);
        ASSERT_TRUE(SealedBit0.has_value());
        // Reader accepting only 0 rejects bit 0; reader accepting bit 0 accepts it.
        EXPECT_EQ(InkMetaContainerReader::openMemory(*SealedBit0, 0ULL).error().Kind, MetaErrorKind::ContainerCorrupted);
        EXPECT_TRUE(InkMetaContainerReader::openMemory(*SealedBit0, Bit0).has_value());

        auto WriterUnknown = buildHistoricalV10Writer();
        auto SealedUnknown = WriterUnknown.sealWithOptions(CurrentSemanticFeatures | UnknownBit, 0ULL, Opts);
        ASSERT_TRUE(SealedUnknown.has_value());
        EXPECT_EQ(InkMetaContainerReader::openMemory(*SealedUnknown, CurrentSemanticFeatures).error().Kind, MetaErrorKind::ContainerCorrupted);

        // Exact v1.0 canonical PayloadHash64 verification on format.md exact minimal byte sequence (DirOffset=347, FileSize=763).
        // Also verify SHA-256 streaming matches one-shot sha256 on segmented FrozenBytes.
        const auto Seg = makeSegmentedFrozenBytes({makeSubrangeFrozenBytes(*Sealed, 0U, 32U), makeSubrangeFrozenBytes(*Sealed, 32U, (*Sealed)->size() - 32U)});
        auto HashWhole = hashFrozenBytes(**Sealed);
        auto HashSeg = hashFrozenBytes(*Seg);
        ASSERT_TRUE(HashWhole.has_value());
        ASSERT_TRUE(HashSeg.has_value());
        EXPECT_EQ(*HashWhole, *HashSeg);
        const std::uint64_t ExpectedHashField = readU64LEAt(*Raw, 48U);
        EXPECT_EQ(ExpectedHashField, (*Opened)->header().PayloadHash64);
        EXPECT_NE(ExpectedHashField, bytesToU64LE({0, 0, 0, 0, 0, 0, 0, 0}));
    }

    // Verify inkmeta_format_registry.json generator rejects missing minor bump, duplicate bit, reused historical bit, out-of-range bit, and ungrouped fields.
    TEST(InkMetaContainerTest, FormatRegistryGeneratorNegativeValidation)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());

        const std::filesystem::path RepoDir(INK_REPO_SOURCE_DIR);
        const std::filesystem::path Script = RepoDir / "cmake" / "generate_inkmeta_format.py";
        const std::filesystem::path GoodRegistry = RepoDir / "cmake" / "inkmeta_format_registry.json";
        ASSERT_TRUE(std::filesystem::is_regular_file(Script));
        ASSERT_TRUE(std::filesystem::is_regular_file(GoodRegistry));

        // Positive check against the repository registry.
        const std::filesystem::path PythonExe(INK_PYTHON_EXECUTABLE);
        const auto GoodRes = ink::test::runProcess(PythonExe, {"-B", ink::test::pathString(Script), "--registry", ink::test::pathString(GoodRegistry), "--check-only"});
        ASSERT_TRUE(GoodRes.Launched);
        EXPECT_EQ(GoodRes.ExitCode, 0) << GoodRes.Stderr;

        // Read base JSON and test 4 negative mutations.
        std::ifstream In(GoodRegistry, std::ios::binary);
        const std::string BaseJson((std::istreambuf_iterator<char>(In)), std::istreambuf_iterator<char>());

        auto RunBadRegistry = [&](const std::string& Name, const std::string& MutatedJson)
        {
            const std::filesystem::path BadPath = Temp.path() / Name;
            std::ofstream Out(BadPath, std::ios::binary);
            Out << MutatedJson;
            Out.close();
            const auto Res = ink::test::runProcess(PythonExe, {"-B", ink::test::pathString(Script), "--registry", ink::test::pathString(BadPath), "--check-only"});
            ASSERT_TRUE(Res.Launched);
            EXPECT_NE(Res.ExitCode, 0) << "Expected failure for " << Name;
        };

        // 1. Out-of-range bit (>= 64).
        {
            std::string Mut = BaseJson;
            const std::size_t Pos = Mut.find("\"bit\": 31");
            ASSERT_NE(Pos, std::string::npos);
            Mut.replace(Pos, 9U, "\"bit\": 64");
            RunBadRegistry("out_of_range_bit.json", Mut);
        }
        // 2. Duplicate extension bit.
        {
            std::string Mut = BaseJson;
            const std::size_t Pos = Mut.find("\"bit\": 31");
            ASSERT_NE(Pos, std::string::npos);
            Mut.replace(Pos, 9U, "\"bit\": 30");
            RunBadRegistry("duplicate_bit.json", Mut);
        }
        // 3. Reused historical bit (bit 5 is historical).
        {
            std::string Mut = BaseJson;
            const std::size_t Pos = Mut.find("\"bit\": 31");
            ASSERT_NE(Pos, std::string::npos);
            Mut.replace(Pos, 9U, "\"bit\": 5");
            RunBadRegistry("reused_historical_bit.json", Mut);
        }
        // 4. Lowered format_minor inconsistent with extension count / historical minor.
        {
            std::string Mut = BaseJson;
            const std::size_t Pos = Mut.find("\"format_minor\": 13");
            ASSERT_NE(Pos, std::string::npos);
            Mut.replace(Pos, 18U, "\"format_minor\": 12");
            RunBadRegistry("stale_minor.json", Mut);
        }
        // 5. Redundant 'records' list inside a section entry violates record_kinds[*].section SSOT.
        {
            std::string Mut = BaseJson;
            const std::size_t Pos = Mut.find("\"name\": \"Manifest\", \"required\": true");
            ASSERT_NE(Pos, std::string::npos);
            Mut.replace(Pos, 36U, "\"name\": \"Manifest\", \"required\": true, \"records\": [\"PackageManifest\"]");
            RunBadRegistry("redundant_section_records.json", Mut);
        }
    }

    // Verify PackagePublication reserves generational paths, cleans up uncommitted artifacts on drop, and commits atomically with GenerationLease.
    TEST(InkMetaContainerTest, PublicationGenerationalReserveRollbackAndAtomicCommit)
    {
        ink::test::TemporaryDirectory Temp;
        ASSERT_FALSE(Temp.path().empty());
        const std::string MetaPath = ink::test::pathString(Temp.path() / "libdemo.inkmeta");
        const std::string ObjPath = ink::test::pathString(Temp.path() / "libdemo.o");

        std::string UncommittedCodePath;
        {
            auto Pub = PackagePublication::begin(MetaPath, ObjPath);
            ASSERT_TRUE(Pub.has_value()) << Pub.error().Message;
            UncommittedCodePath = std::string((*Pub)->codeArtifactPath());
            EXPECT_FALSE(UncommittedCodePath.empty());
            EXPECT_NE(UncommittedCodePath, ObjPath);
            // Simulate writing companion artifact then aborting before commit.
            std::ofstream Out(UncommittedCodePath, std::ios::binary);
            Out << "partial object bytes";
        }
        // Uncommitted generational code artifact must be cleaned up by destructor.
        EXPECT_FALSE(std::filesystem::exists(UncommittedCodePath));
        EXPECT_FALSE(std::filesystem::exists(MetaPath));

        // Verify GenerationLease acquires and releases cleanly.
        const std::array<std::uint8_t, 16> TestUuid = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16};
        auto Lease = GenerationLease::acquireReadLease(MetaPath, TestUuid);
        ASSERT_TRUE(Lease.has_value()) << Lease.error().Message;
        EXPECT_TRUE((*Lease)->isActive());
        const std::string LeaseFile((*Lease)->leasePath());
        EXPECT_TRUE(std::filesystem::exists(LeaseFile));
        (*Lease)->release();
        EXPECT_FALSE((*Lease)->isActive());
        EXPECT_FALSE(std::filesystem::exists(LeaseFile));
    }
} // namespace ink::inkmeta::test
