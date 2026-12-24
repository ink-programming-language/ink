#include "ink/core/numeric/numeric_literal.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string_view>
#include <system_error>

namespace ink::core::test
{
    static_assert(!UnsignedInteger<bool>);
    static_assert(!UnsignedInteger<char>);
    static_assert(!UnsignedInteger<char32_t>);
    static_assert(UnsignedInteger<std::uint8_t>);
    static_assert(UnsignedInteger<std::uint64_t>);

    // Decimal parsing accepts valid unsigned numbers across widths and rejects empty, signed, whitespace, or overflowing text.
    TEST(NumericLiteralTest, ParsesUnsignedDecimalAndRejectsMalformedInputs)
    {
        EXPECT_EQ(parseUnsignedDecimal<std::uint8_t>("0"), 0U);
        EXPECT_EQ(parseUnsignedDecimal<std::uint8_t>("255"), 255U);
        EXPECT_EQ(parseUnsignedDecimal<std::uint64_t>("18446744073709551615"), 18446744073709551615ULL);

        const auto Overflow8 = parseUnsignedDecimal<std::uint8_t>("256");
        ASSERT_FALSE(Overflow8.has_value());
        EXPECT_EQ(Overflow8.error(), std::errc::result_out_of_range);

        const auto Overflow64 = parseUnsignedDecimal<std::uint64_t>("18446744073709551616");
        ASSERT_FALSE(Overflow64.has_value());
        EXPECT_EQ(Overflow64.error(), std::errc::result_out_of_range);

        for (const char* Bad : {"", " ", "+1", "-1", "1 ", " 1", "0x10", "12a"})
        {
            const auto Result = parseUnsignedDecimal<std::uint64_t>(Bad);
            ASSERT_FALSE(Result.has_value()) << Bad;
            EXPECT_EQ(Result.error(), std::errc::invalid_argument) << Bad;
        }
    }

    // Radix-aware parsing validates binary, octal, decimal, and hexadecimal prefixes, case-insensitive digits, and overflow boundaries.
    TEST(NumericLiteralTest, ValidatesPrefixesDigitsAndOverflowAcrossAllBases)
    {
        EXPECT_EQ(parseUnsigned<std::uint64_t>("0b101010", NumericBase::Binary), 42ULL);
        EXPECT_EQ(parseUnsigned<std::uint64_t>("0B1111", NumericBase::Binary), 15ULL);
        EXPECT_EQ(parseUnsigned<std::uint64_t>("0o755", NumericBase::Octal), 493ULL);
        EXPECT_EQ(parseUnsigned<std::uint64_t>("0O10", NumericBase::Octal), 8ULL);
        EXPECT_EQ(parseUnsigned<std::uint64_t>("12345", NumericBase::Decimal), 12345ULL);
        EXPECT_EQ(parseUnsigned<std::uint64_t>("0xDeAdBeEf", NumericBase::Hexadecimal), 0xDEADBEEFULL);
        EXPECT_EQ(parseUnsigned<std::uint64_t>("0Xff", NumericBase::Hexadecimal), 255ULL);
        EXPECT_EQ(parseUnsigned<std::uint32_t>("0xFFFFFFFF", NumericBase::Hexadecimal), 0xFFFF'FFFFU);

        // Wrong or missing two-character prefixes must be rejected rather than silently stripped.
        EXPECT_EQ(parseUnsigned<std::uint64_t>("XXff", NumericBase::Hexadecimal).error(), std::errc::invalid_argument);
        EXPECT_EQ(parseUnsigned<std::uint64_t>("1x10", NumericBase::Hexadecimal).error(), std::errc::invalid_argument);
        EXPECT_EQ(parseUnsigned<std::uint64_t>("0b10", NumericBase::Hexadecimal).error(), std::errc::invalid_argument);
        EXPECT_EQ(parseUnsigned<std::uint64_t>("??101", NumericBase::Binary).error(), std::errc::invalid_argument);
        EXPECT_EQ(parseUnsigned<std::uint64_t>("997", NumericBase::Octal).error(), std::errc::invalid_argument);
        EXPECT_EQ(parseUnsigned<std::uint64_t>("0x", NumericBase::Hexadecimal).error(), std::errc::invalid_argument);
        EXPECT_EQ(parseUnsigned<std::uint64_t>("0b", NumericBase::Binary).error(), std::errc::invalid_argument);
        EXPECT_EQ(parseUnsigned<std::uint64_t>("0o", NumericBase::Octal).error(), std::errc::invalid_argument);

        // Out-of-base digits and overflow.
        EXPECT_EQ(parseUnsigned<std::uint64_t>("0b102", NumericBase::Binary).error(), std::errc::invalid_argument);
        EXPECT_EQ(parseUnsigned<std::uint64_t>("0o78", NumericBase::Octal).error(), std::errc::invalid_argument);
        EXPECT_EQ(parseUnsigned<std::uint64_t>("0x1G", NumericBase::Hexadecimal).error(), std::errc::invalid_argument);
        EXPECT_EQ(parseUnsigned<std::uint32_t>("0x100000000", NumericBase::Hexadecimal).error(), std::errc::result_out_of_range);
    }

    // Parsing consumes the entire length-delimited input, distinguishing overflow from a malformed suffix in every radix.
    TEST(NumericLiteralTest, DistinguishesNarrowOverflowFromTrailingGarbage)
    {
        struct ParseCase
        {
                NumericBase Base;
                std::string_view Maximum;
                std::string_view Overflow;
                std::string_view Malformed;
        };
        constexpr ParseCase Cases[] = {
            {NumericBase::Binary, "0B0011111111", "0b100000000", "0b1000000002"},
            {NumericBase::Octal, "0O0377", "0o400", "0o4008"},
            {NumericBase::Decimal, "00255", "256", "256_"},
            {NumericBase::Hexadecimal, "0X00ff", "0x100", "0x100G"},
        };
        for (const auto& Case : Cases)
        {
            SCOPED_TRACE(Case.Maximum);
            EXPECT_EQ(parseUnsigned<std::uint8_t>(Case.Maximum, Case.Base), 255U);
            EXPECT_EQ(parseUnsigned<std::uint8_t>(Case.Overflow, Case.Base), std::unexpected(std::errc::result_out_of_range));
            EXPECT_EQ(parseUnsigned<std::uint8_t>(Case.Malformed, Case.Base), std::unexpected(std::errc::invalid_argument));
        }
        EXPECT_EQ(parseUnsignedDecimal<std::uint32_t>(std::string_view("42\0x", 4)), std::unexpected(std::errc::invalid_argument));
        EXPECT_EQ(parseUnsigned<std::uint32_t>(std::string_view("0xFF\0", 5), NumericBase::Hexadecimal), std::unexpected(std::errc::invalid_argument));
    }
} // namespace ink::core::test
