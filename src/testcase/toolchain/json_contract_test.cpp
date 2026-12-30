#include "ink/core/support/json_string.h"
#include "ink/toolchain/formats/json_mini.h"

#include <gtest/gtest.h>

namespace ink::toolchain::formats::test
{
    // Quoting preserves all control bytes, including NUL, and emits valid JSON for malformed host strings.
    TEST(JsonContractTest, CoreEscapingMatchesEveryStringConsumer)
    {
        std::string Bytes;
        for (char Ch = 0; Ch < 32; ++Ch)
        {
            Bytes.push_back(Ch);
        }
        Bytes.append("\"\\");
        const auto Quoted = core::quoteJsonString(Bytes);
        EXPECT_EQ(Quoted, "\"" + core::escapeJsonContent(Bytes) + "\"");
        const auto Parsed = parseJson(Quoted);
        ASSERT_TRUE(Parsed && Parsed->asString());
        EXPECT_EQ(*Parsed->asString(), Bytes);
        EXPECT_TRUE(parseJson(core::quoteJsonString("\xFF")));
    }

    // Valid surrogate pairs and exponent numbers survive a round trip while integer fields retain their schema type.
    TEST(JsonContractTest, UnicodeAndNumericTypesRoundTrip)
    {
        const auto Parsed = parseJson(R"(["\uD83D\uDE00",1.25e+2,-2])");
        ASSERT_TRUE(Parsed);
        const auto RoundTrip = parseJson(serializeJson(*Parsed));
        ASSERT_TRUE(RoundTrip && RoundTrip->asArray());
        const auto& Items = *RoundTrip->asArray();
        ASSERT_EQ(Items.size(), 3U);
        ASSERT_TRUE(Items[0].asString() && Items[1].asDouble() && Items[2].asInt());
        EXPECT_EQ(*Items[0].asString(), "\xF0\x9F\x98\x80");
        EXPECT_EQ(*Items[1].asDouble(), 125.0);
        EXPECT_EQ(*Items[2].asInt(), -2);
    }

    // Reject bad Unicode, illegal escapes, ambiguous keys and out-of-range numbers before consumer-specific schema checks.
    TEST(JsonContractTest, InvalidTokensAreRejected)
    {
        for (auto Text : {R"("\uD800")", R"("\uD800\u0041")", R"("\uDC00")", R"("\q")", "\"\xC0\xAF\"", "01", "-", "1.", "1e-", "1e309", "1e-999", "9223372036854775808", R"({"a":1,"\u0061":2})"})
        {
            EXPECT_FALSE(parseJson(Text)) << Text;
        }
    }
} // namespace ink::toolchain::formats::test
