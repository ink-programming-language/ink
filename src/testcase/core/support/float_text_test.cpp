#include "ink/core/support/float_text.h"

#include <gtest/gtest.h>

#include <cmath>
#include <limits>

namespace ink::core::test
{
    // The last digit lies just above a binary32 midpoint and would be lost by parsing through double.
    TEST(FloatTextTest, RoundsAtDestinationPrecision)
    {
        EXPECT_EQ(parseDecimalFloat<float>("1.000000059604644775390626"), std::nextafter(1.0F, 2.0F));
        EXPECT_EQ(parseDecimalFloat<double>("4.9406564584124654e-324"), std::numeric_limits<double>::denorm_min());
        EXPECT_EQ(parseDecimalFloat<float>("1.40129846e-45"), std::numeric_limits<float>::denorm_min());
        const auto NegativeZero = parseDecimalFloat<double>("-0.0e-123");
        ASSERT_TRUE(NegativeZero);
        EXPECT_EQ(*NegativeZero, 0.0);
        EXPECT_TRUE(std::signbit(*NegativeZero));
    }

    // Reject C-only input forms and incomplete tokens independently from overflow and underflow.
    TEST(FloatTextTest, DistinguishesInvalidDecimalsFromRangeErrors)
    {
        for (const auto* Bad : {"", " ", "+1", " 1.0", "1.0 ", "0x1p0", "nan", "-inf", "1e+", "1e-999junk"})
        {
            EXPECT_EQ(parseDecimalFloat<double>(Bad), std::unexpected(std::errc::invalid_argument)) << Bad;
        }
        EXPECT_EQ(parseDecimalFloat<double>(std::string_view("1.2\0junk", 8)), std::unexpected(std::errc::invalid_argument));
        EXPECT_EQ(parseDecimalFloat<double>(std::string_view("1.25e9", 4)), 1.25);
        EXPECT_EQ(parseDecimalFloat<double>("1e309"), std::unexpected(std::errc::result_out_of_range));
        EXPECT_EQ(parseDecimalFloat<float>("-1e-100"), std::unexpected(std::errc::result_out_of_range));
    }
} // namespace ink::core::test
