#include "ink/core/source/source_manager.h"
#include "ink/core/source/text_edit.h"

#include <gtest/gtest.h>

#include <cstddef>
#include <string>
#include <vector>

namespace ink::core::test
{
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

        const auto OverLimit = Sources.addSourcelessLineTableBuffer("over-limit.ink", SourceLocation::MaxByteOffset + 1, {0});
        ASSERT_FALSE(OverLimit.has_value());
        EXPECT_EQ(OverLimit.error().Kind, SourceRegistrationErrorKind::SourceTooLarge);
        EXPECT_EQ(OverLimit.error().ByteLength, SourceLocation::MaxByteOffset + 1);
        EXPECT_EQ(Sources.sourceCount(), 1U);

        const auto Normal = Sources.tryAddSource("normal.ink", "func f() -> void {}\n");
        ASSERT_TRUE(Normal.has_value());
        EXPECT_EQ(Sources.sourceCount(), 2U);
        const auto Buffer = Sources.findSource(*Normal);
        ASSERT_NE(Buffer, nullptr);
        EXPECT_TRUE(Buffer->hasSourceText());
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
        EXPECT_TRUE(Buffer->text().empty());
        EXPECT_EQ(Buffer->byteLength(), 30U);
        EXPECT_EQ(Buffer->lineNumber(0U), 1U);
        EXPECT_EQ(Buffer->lineNumber(9U), 1U);
        EXPECT_EQ(Buffer->lineNumber(10U), 2U);
        EXPECT_EQ(Buffer->lineNumber(25U), 3U);
        EXPECT_EQ(Buffer->lineNumber(100U), 3U);

        // Invalid tables leave sourceCount unchanged.
        EXPECT_FALSE(Sources.addSourcelessLineTableBuffer("empty.ink", 10U, {}).has_value());
        EXPECT_FALSE(Sources.addSourcelessLineTableBuffer("nonzero.ink", 10U, {1U}).has_value());
        EXPECT_FALSE(Sources.addSourcelessLineTableBuffer("duplicate.ink", 10U, {0U, 5U, 5U}).has_value());
        EXPECT_FALSE(Sources.addSourcelessLineTableBuffer("decreasing.ink", 10U, {0U, 6U, 4U}).has_value());
        EXPECT_FALSE(Sources.addSourcelessLineTableBuffer("oob.ink", 10U, {0U, 11U}).has_value());
        EXPECT_FALSE(Sources.addSourcelessLineTableBuffer("too_big.ink", SourceLocation::MaxByteOffset + 1, {0U}).has_value());
        EXPECT_EQ(Sources.sourceCount(), 1U);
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
} // namespace ink::core::test
