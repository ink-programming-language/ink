#include "ink/core/numeric/integer_bits.h"
#include "ink/core/support/byte_io.h"
#include "ink/core/support/sha256.h"

#include <gtest/gtest.h>

#include <string_view>

namespace ink::core
{
    // Generic width-parameterized integer parsing shares tokenizer prefixes, supports >256-bit widths, and rejects malformed digits or overflow.
    TEST(CoreNumericLiteralTest, ComptimeMagnitudeAndPrefix)
    {
        EXPECT_EQ(IntegerBits::parseUnsigned(256U, "0Xff", NumericBase::Hexadecimal)->toDecimalString(false), "255");
        EXPECT_EQ(IntegerBits::parseUnsigned(256U, "0o17", NumericBase::Octal)->toDecimalString(false), "15");
        EXPECT_FALSE(IntegerBits::parseUnsigned(256U, "0b12", NumericBase::Binary));
        EXPECT_FALSE(IntegerBits::parseUnsigned(256U, "0x", NumericBase::Hexadecimal));
        EXPECT_FALSE(IntegerBits::parseUnsigned(256U, "0x81", NumericBase::Binary));
        EXPECT_FALSE(IntegerBits::parseUnsigned(256U, "", NumericBase::Decimal));
        EXPECT_FALSE(IntegerBits::parseUnsigned(0U, "1", NumericBase::Decimal));

        const auto Max256 = IntegerBits::parseUnsigned(256U, "0x" + std::string(64U, 'f'), NumericBase::Hexadecimal);
        ASSERT_TRUE(Max256);
        EXPECT_TRUE(Max256->isNegative());
        const auto Overflow256 = IntegerBits::parseUnsigned(256U, "0x1" + std::string(64U, '0'), NumericBase::Hexadecimal);
        ASSERT_FALSE(Overflow256);
        EXPECT_EQ(Overflow256.error(), std::errc::result_out_of_range);

        // Core supports arbitrary widths beyond Ink's 256-bit comptime_int domain (e.g. 257-bit).
        const auto Pow256 = IntegerBits::parseUnsigned(257U, "0x1" + std::string(64U, '0'), NumericBase::Hexadecimal);
        ASSERT_TRUE(Pow256);
        EXPECT_EQ(Pow256->bitWidth(), 257U);
        EXPECT_EQ(Pow256->words().size(), 5U);
        EXPECT_EQ(Pow256->words()[4U], 1U);
    }

    // The same reader accepts canonical ULEB64 and fixed little-endian fields and rejects value truncation or invalid widths.
    TEST(CoreByteIoTest, BoundariesAndWireOrder)
    {
        std::vector<std::uint8_t> Data;
        appendLeb128(Data, UINT64_MAX);
        ASSERT_EQ(Data.size(), 10U);
        EXPECT_EQ(Data.back(), 1U);
        ASSERT_TRUE(appendLittleEndian(Data, 0x12345678U, 4U));
        EXPECT_EQ(Data[10], 0x78U);
        EXPECT_FALSE(appendLittleEndian(Data, 1U, 9U));
        EXPECT_FALSE(appendLittleEndian(Data, std::uint64_t{1U} << 32U, 4U));
        EXPECT_FALSE(appendLittleEndian(Data, 0x100U, 1U));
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

    // Core SHA-256 matches FIPS 180-4 test vectors (empty, single-block, 56-byte boundary, and multi-block) and hex helpers round-trip cleanly.
    TEST(CoreSha256Test, MatchesFips1804VectorsAndHexRoundTrip)
    {
        auto HashText = [](std::string_view Text)
        {
            const std::span<const std::uint8_t> Bytes(reinterpret_cast<const std::uint8_t*>(Text.data()), Text.size());
            return toLowerHex(sha256(Bytes));
        };
        EXPECT_EQ(HashText(""), "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
        EXPECT_EQ(HashText("abc"), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
        EXPECT_EQ(HashText("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"), "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
        EXPECT_EQ(HashText(std::string(64U, 'a')), "ffe054fe7ae0cb6dc65c3af9b61d5209f439851db43d0ba5997337df154668eb");

        const auto Decoded = fromLowerHex("0123456789abcdef");
        ASSERT_TRUE(Decoded);
        EXPECT_EQ(toLowerHex(*Decoded), "0123456789abcdef");
        EXPECT_FALSE(fromLowerHex("abc"));
        EXPECT_FALSE(fromLowerHex("AABB"));
        EXPECT_FALSE(fromLowerHex("zz"));
    }
} // namespace ink::core
