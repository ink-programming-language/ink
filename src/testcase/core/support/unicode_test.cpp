#include "ink/core/support/unicode.h"
#include "ink/core/support/quoted_string.h"

#include <gtest/gtest.h>

#include <string>
#include <string_view>

namespace ink::core::test
{
    // Character literals keep printable ASCII and escape delimiters and non-ASCII scalars using uppercase hexadecimal.
    TEST(CoreUnicodeTest, QuotesCharacterLiterals)
    {
        EXPECT_EQ(quotedCharacter(U' '), "' '");
        EXPECT_EQ(quotedCharacter(U'~'), "'~'");
        EXPECT_EQ(quotedCharacter(U'\''), "'\\u{27}'");
        EXPECT_EQ(quotedCharacter(U'\\'), "'\\u{5C}'");
        EXPECT_EQ(quotedCharacter(U'\0'), "'\\u{0}'");
        EXPECT_EQ(quotedCharacter(U'\n'), "'\\u{A}'");
        EXPECT_EQ(quotedCharacter(0x7FU), "'\\u{7F}'");
        EXPECT_EQ(quotedCharacter(0x10FFFFU), "'\\u{10FFFF}'");
    }

    // isUnicodeScalarValue accepts valid BMP and astral code points and rejects UTF-16 surrogates and values above U+10FFFF.
    TEST(CoreUnicodeTest, ClassifiesUnicodeScalarValuesAtBoundaries)
    {
        EXPECT_TRUE(isUnicodeScalarValue(U'\0'));
        EXPECT_TRUE(isUnicodeScalarValue(U'A'));
        EXPECT_TRUE(isUnicodeScalarValue(0x7FU));
        EXPECT_TRUE(isUnicodeScalarValue(0xD7FFU));
        EXPECT_FALSE(isUnicodeScalarValue(0xD800U));
        EXPECT_FALSE(isUnicodeScalarValue(0xDFFFU));
        EXPECT_TRUE(isUnicodeScalarValue(0xE000U));
        EXPECT_TRUE(isUnicodeScalarValue(0x10FFFFU));
        EXPECT_FALSE(isUnicodeScalarValue(0x110000U));
    }

    // appendUtf8 and decodeUtf8 round-trip 1-, 2-, 3-, and 4-byte UTF-8 boundary scalar values without loss.
    TEST(CoreUnicodeTest, RoundTripsValidUtf8AcrossAllByteLengths)
    {
        for (const char32_t Scalar : {char32_t{0x0000}, char32_t{0x0041}, char32_t{0x007F}, char32_t{0x0080}, char32_t{0x00E9}, char32_t{0x07FF}, char32_t{0x0800}, char32_t{0x4E2D}, char32_t{0xD7FF}, char32_t{0xE000}, char32_t{0xFFFF}, char32_t{0x10000}, char32_t{0x1F680}, char32_t{0x10FFFF}})
        {
            std::string Encoded;
            appendUtf8(Encoded, Scalar);
            const Utf8DecodeResult Decoded = decodeUtf8(Encoded, 0);
            EXPECT_TRUE(Decoded.Valid) << static_cast<std::uint32_t>(Scalar);
            EXPECT_EQ(Decoded.Value, Scalar);
            EXPECT_EQ(Decoded.Length, Encoded.size());
        }
        EXPECT_FALSE(decodeUtf8("abc", 3).Valid);
        EXPECT_EQ(decodeUtf8("abc", 3).Length, 0U);
    }

    // decodeUtf8 rejects overlong sequences, UTF-16 surrogates, out-of-range scalars, stray continuations, and truncated sequences with exact error lengths.
    TEST(CoreUnicodeTest, RejectsMalformedUtf8SequencesWithPreciseAdvanceLengths)
    {
        // Overlong 2-byte (C0 AF / C1 BF), overlong 3-byte (E0 80 80), overlong 4-byte (F0 80 80 80).
        const std::string Overlong2("\xC0\xAF", 2);
        EXPECT_FALSE(decodeUtf8(Overlong2, 0).Valid);
        EXPECT_EQ(decodeUtf8(Overlong2, 0).Length, 2U);

        const std::string Overlong3("\xE0\x80\x80", 3);
        EXPECT_FALSE(decodeUtf8(Overlong3, 0).Valid);
        EXPECT_EQ(decodeUtf8(Overlong3, 0).Length, 3U);

        const std::string Overlong4("\xF0\x80\x80\x80", 4);
        EXPECT_FALSE(decodeUtf8(Overlong4, 0).Valid);
        EXPECT_EQ(decodeUtf8(Overlong4, 0).Length, 4U);

        // Surrogate U+D800 (ED A0 80) and above U+10FFFF (F4 90 80 80, F5 80 80 80).
        const std::string Surrogate("\xED\xA0\x80", 3);
        EXPECT_FALSE(decodeUtf8(Surrogate, 0).Valid);
        EXPECT_EQ(decodeUtf8(Surrogate, 0).Length, 3U);

        const std::string AboveMax("\xF4\x90\x80\x80", 4);
        EXPECT_FALSE(decodeUtf8(AboveMax, 0).Valid);
        EXPECT_EQ(decodeUtf8(AboveMax, 0).Length, 4U);

        const std::string InvalidLead("\xF5\x80\x80\x80", 4);
        EXPECT_FALSE(decodeUtf8(InvalidLead, 0).Valid);
        EXPECT_EQ(decodeUtf8(InvalidLead, 0).Length, 4U);

        // Stray continuation byte and truncated 3-byte sequence followed by ASCII.
        const std::string StrayCont("\x80", 1);
        EXPECT_FALSE(decodeUtf8(StrayCont, 0).Valid);
        EXPECT_EQ(decodeUtf8(StrayCont, 0).Length, 1U);

        const std::string Truncated("\xE2\x82X", 3);
        EXPECT_FALSE(decodeUtf8(Truncated, 0).Valid);
        EXPECT_EQ(decodeUtf8(Truncated, 0).Length, 2U);
    }
} // namespace ink::core::test
