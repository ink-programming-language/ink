#include "ink/core/numeric/integer_bits.h"
#include "ink/core/support/byte_io.h"

#include <gtest/gtest.h>

namespace ink::core
{
    // Checked magnitude parsing shares tokenizer prefixes and never silently discards a malformed digit.
    TEST(CoreNumericLiteralTest, ComptimeMagnitudeAndPrefix)
    {
        EXPECT_EQ(parseComptimeInteger("0Xff", NumericBase::Hexadecimal)->toDecimalString(true), "255");
        EXPECT_EQ(parseComptimeInteger("0o17", NumericBase::Octal)->toDecimalString(true), "15");
        EXPECT_FALSE(parseComptimeInteger("0b12", NumericBase::Binary));
        EXPECT_FALSE(parseComptimeInteger("0x", NumericBase::Hexadecimal));
        EXPECT_FALSE(parseComptimeInteger("0x81", NumericBase::Binary));
        EXPECT_FALSE(parseComptimeInteger("", NumericBase::Decimal));
        const auto Overflow = parseComptimeInteger("0x8" + std::string(63U, '0'), NumericBase::Hexadecimal);
        ASSERT_FALSE(Overflow);
        EXPECT_EQ(Overflow.error(), std::errc::result_out_of_range);
    }

    // The same reader accepts canonical ULEB64 and fixed little-endian fields without confusing their widths.
    TEST(CoreByteIoTest, BoundariesAndWireOrder)
    {
        std::vector<std::uint8_t> Data;
        appendLeb128(Data, UINT64_MAX);
        ASSERT_EQ(Data.size(), 10U);
        EXPECT_EQ(Data.back(), 1U);
        ASSERT_TRUE(appendLittleEndian(Data, 0x12345678U, 4U));
        EXPECT_EQ(Data[10], 0x78U);
        EXPECT_FALSE(appendLittleEndian(Data, 1U, 9U));
        ByteReader Reader(Data);
        EXPECT_EQ(Reader.readLeb128(), UINT64_MAX);
        EXPECT_EQ(Reader.readLittleEndian(4U), 0x12345678U);
        EXPECT_TRUE(Reader.atEnd());
        EXPECT_FALSE(Reader.readByte());
        EXPECT_FALSE(ByteReader(Data).readLeb32());
        Data[9U] = 2U;
        EXPECT_FALSE(ByteReader(Data).readLeb128());
        Data[9U] = 0U;
        EXPECT_FALSE(ByteReader(Data).readLeb128());
        EXPECT_FALSE(ByteReader(Data).readLittleEndian(9U));
    }
} // namespace ink::core
