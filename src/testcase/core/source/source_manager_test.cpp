#include "ink/core/source/source_manager.h"
#include "ink/core/source/text_edit.h"

#include <gtest/gtest.h>

#include <array>
#include <barrier>
#include <cstddef>
#include <limits>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

namespace ink::core::test
{
    // Invalid locations are distinct from byte zero, and raw encodings and std::hash round-trip equal locations.
    TEST(SourceLocationTest, InvalidAndZeroOffsetAreDistinct)
    {
        constexpr SourceLocation Invalid;
        constexpr auto Zero = SourceLocation::fromByteOffset(0);
        static_assert(Invalid.isInvalid() && Zero.isValid());
        EXPECT_NE(Invalid, Zero);
        EXPECT_EQ(Zero.getByteOffset(), 0U);
        EXPECT_EQ(SourceLocation::getFromRawEncoding(Zero.getRawEncoding()), Zero);

        std::unordered_set<SourceLocation> Seen{Invalid, Zero, SourceLocation::fromByteOffset(42)};
        EXPECT_EQ(Seen.size(), 3U);
        EXPECT_TRUE(Seen.contains(Zero));
    }

    // Offset arithmetic handles both ends of the encoding without wrapping.
    TEST(SourceLocationTest, CheckedOffsetArithmetic)
    {
        const auto First = SourceLocation::fromByteOffset(0);
        const auto Last = SourceLocation::fromByteOffset(SourceLocation::MaxByteOffset);
        EXPECT_TRUE(First.getLocWithOffset(-1).isInvalid());
        EXPECT_TRUE(Last.getLocWithOffset(1).isInvalid());
        EXPECT_TRUE(SourceLocation::fromByteOffset(SourceLocation::MaxByteOffset + 1).isInvalid());
        EXPECT_TRUE(SourceLocation{}.getLocWithOffset(1).isInvalid());
        EXPECT_TRUE(First.getLocWithOffset(std::numeric_limits<std::int64_t>::min()).isInvalid());
        EXPECT_TRUE(First.getLocWithOffset(std::numeric_limits<std::int64_t>::max()).isInvalid());
        EXPECT_EQ(First.getLocWithOffset(123).getByteOffset(), 123U);
        EXPECT_EQ(Last.getLocWithOffset(-static_cast<std::int64_t>(SourceLocation::MaxByteOffset)), First);
        EXPECT_LT(First, Last);
        EXPECT_LE(First, First);
        EXPECT_GT(Last, First);
        EXPECT_GE(Last, Last);
    }

    // Half-open ranges distinguish invalid, reversed, nonempty and valid EOF ranges.
    TEST(SourceLocationTest, RangeValidityAndContainment)
    {
        EXPECT_TRUE(SourceRange{}.isInvalid());
        EXPECT_FALSE(SourceRange{}.empty());
        EXPECT_TRUE(SourceRange::fromByteOffsets(9, 2).isInvalid());
        auto Range = SourceRange::fromByteOffsets(2, 9);
        EXPECT_EQ(Range.size(), 7U);
        EXPECT_TRUE(Range.fullyContains(SourceRange::fromByteOffsets(3, 9)));
        EXPECT_TRUE(Range.fullyContains(SourceRange(SourceLocation::fromByteOffset(9))));
        EXPECT_FALSE(Range.fullyContains(SourceRange::fromByteOffsets(1, 9)));
        EXPECT_FALSE(Range.fullyContains({}));
        Range.setBegin(SourceLocation::fromByteOffset(4));
        Range.setEnd(SourceLocation::fromByteOffset(4));
        EXPECT_TRUE(Range.empty());
        EXPECT_EQ(Range.size(), 0U);
    }

    // Pre-registration source length checks accept MaxByteOffset and reject MaxByteOffset + 1 without registering.
    TEST(SourceManagerTest, ValidatesRepresentableLengthBeforeRegistration)
    {
        EXPECT_TRUE(SourceManager::isRepresentableSourceLength(0));
        EXPECT_TRUE(SourceManager::isRepresentableSourceLength(SourceLocation::MaxByteOffset));
        EXPECT_FALSE(SourceManager::isRepresentableSourceLength(SourceLocation::MaxByteOffset + 1));

        SourceManager Sources;
        const auto AtLimit = Sources.addSourcelessLineTableBuffer("at-limit.ink", SourceLocation::MaxByteOffset, {0});
        ASSERT_TRUE(AtLimit.has_value());
        EXPECT_EQ(Sources.sourceCount(), 1U);
        const auto AtLimitBuffer = Sources.findSource(*AtLimit);
        ASSERT_NE(AtLimitBuffer, nullptr);
        EXPECT_EQ(AtLimitBuffer->byteColumn(1, SourceLocation::MaxByteOffset), SourceLocation::MaxByteOffset + 1);
        EXPECT_EQ(AtLimitBuffer->byteColumn(1, std::numeric_limits<std::size_t>::max()), SourceLocation::MaxByteOffset + 1);

        const auto OverLimit = Sources.addSourcelessLineTableBuffer("over-limit.ink", SourceLocation::MaxByteOffset + 1, {0});
        ASSERT_FALSE(OverLimit.has_value());
        EXPECT_EQ(OverLimit.error().Kind, SourceRegistrationErrorKind::SourceTooLarge);
        EXPECT_EQ(OverLimit.error().ByteLength, SourceLocation::MaxByteOffset + 1);
        EXPECT_EQ(OverLimit.error().MaxByteLength, SourceLocation::MaxByteOffset);
        EXPECT_FALSE(OverLimit.error().Message.empty());
        EXPECT_EQ(Sources.sourceCount(), 1U);

        const auto Normal = Sources.tryAddSource("normal.ink", "func f() -> void {}\n");
        ASSERT_TRUE(Normal.has_value());
        EXPECT_EQ(Sources.sourceCount(), 2U);
        const auto Buffer = Sources.findSource(*Normal);
        ASSERT_NE(Buffer, nullptr);
        EXPECT_TRUE(Buffer->hasSourceText());
        EXPECT_EQ(Buffer->tryText(), "func f() -> void {}\n");
        EXPECT_EQ(Buffer->byteLength(), 20U);
    }

    // Sourceless line-table buffers clamp offsets to ByteLength instead of empty Text and reject malformed tables.
    TEST(SourceManagerTest, SupportsSourcelessLineTableBuffersAndRejectsInvalidTables)
    {
        SourceManager Sources;
        const auto Sourceless = Sources.addSourcelessLineTableBuffer("dep/mod.ink", 30U, {0U, 10U, 20U});
        ASSERT_TRUE(Sourceless.has_value());
        EXPECT_EQ(Sources.sourceCount(), 1U);

        const auto Buffer = Sources.findSource(*Sourceless);
        ASSERT_NE(Buffer, nullptr);
        EXPECT_FALSE(Buffer->hasSourceText());
        EXPECT_FALSE(Buffer->tryText().has_value());
        EXPECT_TRUE(Buffer->text().empty());
        EXPECT_EQ(Buffer->byteLength(), 30U);
        EXPECT_EQ(Buffer->lineNumber(0U), 1U);
        EXPECT_EQ(Buffer->lineNumber(9U), 1U);
        EXPECT_EQ(Buffer->lineNumber(10U), 2U);
        EXPECT_EQ(Buffer->lineNumber(25U), 3U);
        EXPECT_EQ(Buffer->lineNumber(100U), 3U);

        const std::vector<std::size_t> InvalidTables[] = {
            {},
            {1U},
            {0U, 5U, 5U},
            {0U, 6U, 4U},
            {0U, 11U},
        };
        for (const auto& Table : InvalidTables)
        {
            SCOPED_TRACE(::testing::PrintToString(Table));
            const auto Failed = Sources.addSourcelessLineTableBuffer("invalid.ink", 10U, Table);
            ASSERT_FALSE(Failed.has_value());
            EXPECT_EQ(Failed.error().Kind, SourceRegistrationErrorKind::InvalidLineTable);
            EXPECT_EQ(Failed.error().ByteLength, 10U);
            EXPECT_EQ(Failed.error().MaxByteLength, SourceLocation::MaxByteOffset);
            EXPECT_FALSE(Failed.error().Message.empty());
            EXPECT_EQ(Sources.sourceCount(), 1U);
        }
        const auto InvalidBoth = Sources.addSourcelessLineTableBuffer("too_big.ink", SourceLocation::MaxByteOffset + 1, {});
        ASSERT_FALSE(InvalidBoth.has_value());
        EXPECT_EQ(InvalidBoth.error().Kind, SourceRegistrationErrorKind::SourceTooLarge);
        EXPECT_EQ(Sources.sourceCount(), 1U);
    }

    // Byte columns include both CRLF bytes and clamp out-of-line offsets to the first or last valid position, including EOF.
    TEST(SourceManagerTest, ClampsByteColumnsAtLineBoundariesAndEof)
    {
        SourceManager Sources;
        const auto Text = Sources.tryAddSource("main.ink", "a\r\n\nbc");
        const auto Table = Sources.addSourcelessLineTableBuffer("dep.ink", 6U, {0U, 3U, 4U});
        ASSERT_TRUE(Text && Table);
        constexpr auto MaxOffset = std::numeric_limits<std::size_t>::max();
        for (const auto Id : {*Text, *Table})
        {
            const auto Buffer = Sources.findSource(Id);
            ASSERT_NE(Buffer, nullptr);
            SCOPED_TRACE(Buffer->name());
            EXPECT_EQ(Buffer->byteColumn(1, 1), 2U);
            EXPECT_EQ(Buffer->byteColumn(1, 2), 3U);
            EXPECT_EQ(Buffer->byteColumn(1, 3), 3U);
            EXPECT_EQ(Buffer->byteColumn(1, MaxOffset), 3U);
            EXPECT_EQ(Buffer->byteColumn(2, MaxOffset), 1U);
            EXPECT_EQ(Buffer->byteColumn(3, 3), 1U);
            EXPECT_EQ(Buffer->byteColumn(3, 6), 3U);
            EXPECT_EQ(Buffer->lineNumber(MaxOffset), 3U);
            EXPECT_EQ(Buffer->byteColumn(3, MaxOffset), 3U);
            EXPECT_EQ(Buffer->byteColumn(MaxOffset, MaxOffset), 1U);
        }
    }

    // Line-table computation handles empty buffers, LF, CR, CRLF, and trailing newlines accurately, and concurrent readers/writers stay consistent.
    TEST(SourceManagerTest, ComputesLineStartsAcrossLineEndingsAndSupportsConcurrentAccess)
    {
        SourceManager Sources;
        const auto Empty = Sources.tryAddSource("empty.ink", "");
        ASSERT_TRUE(Empty.has_value());
        const auto EmptyBuf = Sources.findSource(*Empty);
        ASSERT_NE(EmptyBuf, nullptr);
        EXPECT_EQ(EmptyBuf->lineStarts(), (std::vector<std::size_t>{0U}));
        EXPECT_EQ(EmptyBuf->lineNumber(0U), 1U);
        EXPECT_EQ(EmptyBuf->byteColumn(1U, std::numeric_limits<std::size_t>::max()), 1U);

        const auto Mixed = Sources.tryAddSource("mixed.ink", "a\r\nb\rc\nd\r\n");
        ASSERT_TRUE(Mixed.has_value());
        const auto MixedBuf = Sources.findSource(*Mixed);
        ASSERT_NE(MixedBuf, nullptr);
        EXPECT_EQ(MixedBuf->lineStarts(), (std::vector<std::size_t>{0U, 3U, 5U, 7U, 10U}));
        EXPECT_EQ(MixedBuf->lineNumber(0U), 1U);
        EXPECT_EQ(MixedBuf->lineNumber(2U), 1U);
        EXPECT_EQ(MixedBuf->lineNumber(3U), 2U);
        EXPECT_EQ(MixedBuf->lineNumber(5U), 3U);
        EXPECT_EQ(MixedBuf->lineNumber(7U), 4U);
        EXPECT_EQ(MixedBuf->lineNumber(10U), 5U);
        EXPECT_EQ(MixedBuf->byteColumn(5U, 10U), 1U);
        EXPECT_EQ(MixedBuf->byteColumn(5U, std::numeric_limits<std::size_t>::max()), 1U);

        constexpr std::size_t ThreadCount = 4U;
        constexpr std::size_t PerThread = 32U;
        std::barrier Sync(static_cast<std::ptrdiff_t>(ThreadCount));
        std::array<std::vector<SourceId>, ThreadCount> Registered;
        std::array<std::thread, ThreadCount> Workers;
        for (std::size_t ThreadIndex = 0; ThreadIndex < ThreadCount; ++ThreadIndex)
        {
            Workers[ThreadIndex] = std::thread([&, ThreadIndex]()
                                               {
                                                   Sync.arrive_and_wait();
                                                   for (std::size_t Iter = 0; Iter < PerThread; ++Iter)
                                                   {
                                                       const std::string Name = "t" + std::to_string(ThreadIndex) + "_" + std::to_string(Iter) + ".ink";
                                                       const std::string Body = "var v" + std::to_string(Iter) + " = 1;\n";
                                                       const auto Added = Sources.tryAddSource(Name, Body);
                                                       if (Added.has_value())
                                                       {
                                                           Registered[ThreadIndex].push_back(*Added);
                                                           const auto Found = Sources.findSource(*Added);
                                                           EXPECT_NE(Found, nullptr);
                                                           if (Found != nullptr)
                                                           {
                                                               EXPECT_EQ(Found->text(), Body);
                                                           }
                                                       }
                                                   }
                                               });
        }
        for (auto& Worker : Workers)
        {
            Worker.join();
        }
        EXPECT_EQ(Sources.sourceCount(), 2U + ThreadCount * PerThread);
        std::unordered_set<SourceId> UniqueIds;
        for (const auto& Ids : Registered)
        {
            for (const SourceId Id : Ids)
            {
                EXPECT_TRUE(UniqueIds.insert(Id).second);
                EXPECT_NE(Sources.findSource(Id), nullptr);
            }
        }
    }

    // Byte slices preserve embedded NUL and check both ordering and the exclusive end.
    TEST(SourceManagerTest, ChecksSourceRangeBeforeSlicing)
    {
        constexpr std::string_view Text("a\0bc", 4U);
        EXPECT_EQ(sourceTextInRange(Text, SourceRange::fromByteOffsets(1, 4)), std::string_view("\0bc", 3U));
        EXPECT_TRUE(sourceTextInRange(Text, SourceRange::fromByteOffsets(4, 4)).empty());
        EXPECT_TRUE(sourceTextInRange(Text, SourceRange::fromByteOffsets(4, 3)).empty());
        EXPECT_TRUE(sourceTextInRange(Text, SourceRange::fromByteOffsets(1, 5)).empty());
        EXPECT_TRUE(sourceTextInRange(Text, {}).empty());
    }

    // TextEdit preserves half-open source ranges and UTF-8 replacement text with value equality.
    TEST(SourceManagerTest, TextEditPreservesSpanAndReplacement)
    {
        const TextEdit First{SourceRange::fromByteOffsets(4, 9), "hello"};
        const TextEdit Same{SourceRange::fromByteOffsets(4, 9), "hello"};
        const TextEdit Different{SourceRange::fromByteOffsets(4, 9), "world"};
        EXPECT_EQ(First, Same);
        EXPECT_NE(First, Different);
    }

    // SourceId supports deterministic ordering and SourceBuffer computes one-based byte columns safely.
    TEST(SourceManagerTest, OrdersSourceIdsAndComputesByteColumns)
    {
        static_assert(SourceId{} < SourceId(1U));
        static_assert(SourceId(2U) < SourceId(5U));
        static_assert(SourceId(5U) == SourceId(5U));

        SourceManager Sources;
        EXPECT_EQ(Sources.findSource(SourceId{}), nullptr);
        EXPECT_EQ(Sources.findSource(SourceId(999999U)), nullptr);

        const auto Id = Sources.tryAddSource("cols.ink", "ab\ncdef\n");
        ASSERT_TRUE(Id.has_value());
        const auto Buffer = Sources.findSource(*Id);
        ASSERT_NE(Buffer, nullptr);
        EXPECT_EQ(Buffer->byteColumn(1U, 0U), 1U);
        EXPECT_EQ(Buffer->byteColumn(1U, 1U), 2U);
        EXPECT_EQ(Buffer->byteColumn(2U, 3U), 1U);
        EXPECT_EQ(Buffer->byteColumn(2U, 6U), 4U);
        EXPECT_EQ(Buffer->byteColumn(0U, 0U), 1U);
        EXPECT_EQ(Buffer->byteColumn(99U, 0U), 1U);
        EXPECT_EQ(Buffer->byteColumn(2U, 0U), 1U);
    }

    // The inverse line lookup accepts EOF and leading CR bytes but rejects aliases, mid-CRLF offsets, continuation bytes and missing text.
    TEST(SourceBufferTest, ResolvesCheckedByteOffsets)
    {
        SourceManager Sources;
        const auto Id = Sources.tryAddSource("utf8.ink", "长\r\nx\n");
        ASSERT_TRUE(Id);
        const auto Buffer = Sources.findSource(*Id);
        ASSERT_TRUE(Buffer);
        EXPECT_EQ(Buffer->byteOffset(1, 1), 0U);
        EXPECT_FALSE(Buffer->byteOffset(1, 2));
        EXPECT_FALSE(Buffer->byteOffset(1, 3));
        EXPECT_EQ(Buffer->byteOffset(1, 4), 3U);
        EXPECT_FALSE(Buffer->byteOffset(1, 5));
        EXPECT_FALSE(Buffer->byteOffset(1, 6));
        EXPECT_EQ(Buffer->byteOffset(2, 1), 5U);
        EXPECT_EQ(Buffer->byteOffset(3, 1), Buffer->byteLength());
        EXPECT_FALSE(Buffer->byteOffset(3, 2));
        EXPECT_FALSE(Buffer->byteOffset(2, std::numeric_limits<std::size_t>::max()));
        EXPECT_FALSE(Buffer->byteOffset(2, 0));
        EXPECT_FALSE(Buffer->byteOffset(0, 1));
        EXPECT_FALSE(Buffer->byteOffset(4, 1));
        const auto Table = Sources.addSourcelessLineTableBuffer("table", 2, {0});
        ASSERT_TRUE(Table);
        const auto MissingText = Sources.findSource(*Table);
        ASSERT_TRUE(MissingText);
        EXPECT_FALSE(MissingText->byteOffset(1, 1));
    }
} // namespace ink::core::test
