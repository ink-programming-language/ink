#include "tokenizer_test_support.h"

namespace ink::frontend::tokenizer::test
{
    // Only an r/R immediately at a token start forms a raw literal prefix.
    TEST_F(TokenizerTest, LiteralPrefixBoundaries)
    {
        expectKinds(lex("r\"abc\" R'c'"), {TokenKind::StringLiteral, TokenKind::CharLiteral});
        expectKinds(lex("r \"abc\" xr\"abc\" f\"abc\" r/**/\"abc\""), {TokenKind::Identifier, TokenKind::StringLiteral, TokenKind::Identifier, TokenKind::StringLiteral, TokenKind::Identifier, TokenKind::StringLiteral, TokenKind::Identifier, TokenKind::StringLiteral});
        expectKinds(lex("f'c' rr'c' R 'c'"), {TokenKind::Identifier, TokenKind::CharLiteral, TokenKind::Identifier, TokenKind::CharLiteral, TokenKind::Identifier, TokenKind::CharLiteral});
    }

    // Adjacent strings remain separate regardless of whitespace or comments between them.
    TEST_F(TokenizerTest, AdjacentStringsNeverMerge)
    {
        for (const auto& Source : {"\"a\" \"b\"", "\"a\"\"b\"", "\"a\"/**/\"b\""})
        {
            const auto Buffer = lex(Source);
            ASSERT_NO_FATAL_FAILURE(expectKinds(Buffer, {TokenKind::StringLiteral, TokenKind::StringLiteral}));
            EXPECT_EQ(Buffer.stringText(Buffer.tokens()[0]), "a");
            EXPECT_EQ(Buffer.stringText(Buffer.tokens()[1]), "b");
        }
    }

    // Wrong-kind access and missing or out-of-range payload entries must never expose raw or unrelated text.
    TEST_F(TokenizerTest, TextResolutionRequiresMatchingKindAndValidPayload)
    {
        const auto Buffer = lex(utf8(u8"e\u0301 \"\\x41\" 'x'"));
        ASSERT_NO_FATAL_FAILURE(expectKinds(Buffer, {TokenKind::Identifier, TokenKind::StringLiteral, TokenKind::CharLiteral}));
        const auto& Identifier = Buffer.tokens()[0];
        const auto& String = Buffer.tokens()[1];
        const auto& Character = Buffer.tokens()[2];
        ASSERT_TRUE(Identifier.hasSidePayload());
        ASSERT_TRUE(String.hasSidePayload());
        ASSERT_NE(Buffer.payloadArena(), nullptr);
        EXPECT_EQ(Buffer.identifierText(Identifier), utf8(u8"\u00E9"));
        EXPECT_EQ(Buffer.stringText(String), "A");
        EXPECT_TRUE(Buffer.stringText(Identifier).empty());
        EXPECT_TRUE(Buffer.identifierText(String).empty());
        EXPECT_TRUE(Buffer.identifierText(Character).empty());
        EXPECT_TRUE(Buffer.stringText(Character).empty());
        EXPECT_EQ(Buffer.charValue(String), char32_t{0});
        EXPECT_FALSE(Buffer.charIsRaw(String));

        const TokenPayloadArena Empty;
        EXPECT_TRUE(TokenBuffer::resolveIdentifierText(Identifier, Buffer.raw(Identifier), nullptr).empty());
        EXPECT_TRUE(TokenBuffer::resolveStringText(String, Buffer.raw(String), nullptr).empty());
        EXPECT_TRUE(TokenBuffer::resolveIdentifierText(Identifier, Buffer.raw(Identifier), &Empty).empty());
        EXPECT_TRUE(TokenBuffer::resolveStringText(String, Buffer.raw(String), &Empty).empty());
    }

    // Each inline string mode requires enough bytes for both delimiters and its optional raw prefix.
    TEST_F(TokenizerTest, InlineStringResolutionRejectsTruncatedSpelling)
    {
        const auto Buffer = lex(R"ink("x" r"x" """x""" R"""x""")ink");
        ASSERT_NO_FATAL_FAILURE(expectKinds(Buffer, {TokenKind::StringLiteral, TokenKind::StringLiteral, TokenKind::StringLiteral, TokenKind::StringLiteral}));
        EXPECT_EQ(Buffer.payloadArena(), nullptr);
        for (const auto& Entry : Buffer.tokens())
        {
            if (Entry.is(TokenKind::EndOfFile))
            {
                break;
            }
            const auto Raw = Buffer.raw(Entry);
            SCOPED_TRACE(Raw);
            ASSERT_FALSE(Entry.hasSidePayload());
            EXPECT_FALSE(Buffer.charIsRaw(Entry));
            EXPECT_EQ(Buffer.stringText(Entry), "x");
            ASSERT_GE(Raw.size(), 3U);
            EXPECT_TRUE(TokenBuffer::resolveStringText(Entry, Raw.substr(0, Raw.size() - 2U), nullptr).empty());
        }
    }

    // Triple delimiters take precedence and may contain isolated one- or two-quote runs.
    TEST_F(TokenizerTest, TripleQuotesAndFirstMatchingDelimiter)
    {
        const auto Buffer = lex(R"ink("""a"b""c""" """a\"""b""" "" r"""""" """""")ink");
        ASSERT_NO_FATAL_FAILURE(expectKinds(Buffer, {TokenKind::StringLiteral, TokenKind::StringLiteral, TokenKind::StringLiteral, TokenKind::StringLiteral, TokenKind::StringLiteral}));
        EXPECT_EQ(Buffer.stringText(Buffer.tokens()[0]), "a\"b\"\"c");
        EXPECT_EQ(Buffer.stringText(Buffer.tokens()[1]), "a\"\"\"b");
        EXPECT_TRUE(Buffer.stringText(Buffer.tokens()[2]).empty());
        EXPECT_EQ(Buffer.stringMode(Buffer.tokens()[3]), StringMode::RawMultiline);
        EXPECT_TRUE(Buffer.stringText(Buffer.tokens()[4]).empty());
        expectKinds(lex(R"ink("""x"""name)ink"), {TokenKind::StringLiteral, TokenKind::Identifier});
    }

    // Triple openers must close as triple strings; single quotes always introduce a character.
    TEST_F(TokenizerTest, UnterminatedLiteralsDoNotBacktrack)
    {
        for (const auto& Source : {"\"", "\"abc", "\"\"\"", "\"\"\"\"", "\"\"\"\"\"", "r\"\"\"", "R\"\"\"abc\"\"", "r\"abc"})
        {
            expectError(Source, DiagnosticKind::UnterminatedString);
        }
        for (const auto& Source : {"'", "'a", "r'", "R'a"})
        {
            expectError(Source, DiagnosticKind::UnterminatedCharacter);
        }
        expectError("'''", DiagnosticKind::InvalidCharacterLength);
        expectError("'''a'''", DiagnosticKind::InvalidCharacterLength);
    }

    // Raw backslashes never escape quotes and can appear in any number before a closing delimiter.
    TEST_F(TokenizerTest, RawBackslashesDoNotAffectDelimiters)
    {
        for (std::size_t Count = 0; Count < 5; ++Count)
        {
            const auto Buffer = lex("r\"a" + std::string(Count, '\\') + "\"");
            ASSERT_NO_FATAL_FAILURE(expectKinds(Buffer, {TokenKind::StringLiteral}));
            EXPECT_EQ(Buffer.stringText(Buffer.tokens()[0]), "a" + std::string(Count, '\\'));
        }
        const auto Buffer = lex(R"ink(r"\n\x41" R"""a\""" r'\')ink");
        ASSERT_NO_FATAL_FAILURE(expectKinds(Buffer, {TokenKind::StringLiteral, TokenKind::StringLiteral, TokenKind::CharLiteral}));
        EXPECT_EQ(Buffer.stringText(Buffer.tokens()[0]), "\\n\\x41");
        EXPECT_EQ(Buffer.stringText(Buffer.tokens()[1]), "a\\");
        EXPECT_EQ(Buffer.charValue(Buffer.tokens()[2]), U'\\');
        EXPECT_TRUE(Buffer.charIsRaw(Buffer.tokens()[2]));
    }

    // Physical newline normalization precedes escapes; line continuations preserve following indentation.
    TEST_F(TokenizerTest, PhysicalNewlinesNormalizeBeforeEscapeProcessing)
    {
        for (const std::string Newline : {"\n", "\r\n", "\r"})
        {
            const auto Ordinary = lex("\"\"\"a" + Newline + "b\\r\"\"\"");
            ASSERT_NO_FATAL_FAILURE(expectKinds(Ordinary, {TokenKind::StringLiteral}));
            EXPECT_EQ(Ordinary.stringText(Ordinary.tokens()[0]), "a\nb\r");
            const auto Raw = lex("r\"\"\"a\\" + Newline + "b\"\"\"");
            ASSERT_NO_FATAL_FAILURE(expectKinds(Raw, {TokenKind::StringLiteral}));
            EXPECT_EQ(Raw.stringText(Raw.tokens()[0]), "a\\\nb");
            const auto Continued = lex("\"a\\" + Newline + "  b\"");
            ASSERT_NO_FATAL_FAILURE(expectKinds(Continued, {TokenKind::StringLiteral}));
            EXPECT_EQ(Continued.stringText(Continued.tokens()[0]), "a  b");
            const auto Character = lex("'\\" + Newline + "a'");
            ASSERT_NO_FATAL_FAILURE(expectKinds(Character, {TokenKind::CharLiteral}));
            EXPECT_EQ(Character.charValue(Character.tokens()[0]), U'a');
        }
    }

    // Short raw literals reject every physical newline; ordinary literals require an immediate backslash.
    TEST_F(TokenizerTest, ShortLiteralNewlineRestrictions)
    {
        for (const std::string Newline : {"\n", "\r\n", "\r"})
        {
            for (const std::string Prefix : {"\"", "r\"", "'", "r'"})
            {
                const std::size_t Begin = Prefix.size() + 1U;
                expectErrorAt(Prefix + "a" + Newline, DiagnosticKind::NewlineInLiteral, Begin, Begin + Newline.size());
            }
            expectError("r\"a\\" + Newline, DiagnosticKind::NewlineInLiteral);
            expectError("r'\\" + Newline, DiagnosticKind::NewlineInLiteral);
            expectError("\"a\\ " + Newline, DiagnosticKind::InvalidEscape);
            expectError("'\\" + Newline + "'", DiagnosticKind::InvalidCharacterLength);
        }
    }

    // Character length counts Unicode scalars, not UTF-8 bytes, UTF-16 code units or grapheme clusters.
    TEST_F(TokenizerTest, CharacterLiteralsContainOneScalar)
    {
        struct Case
        {
                std::string Source;
                char32_t Value;
        };
        const Case Cases[] = {
            {"'a'", U'a'},
            {utf8(u8"'\u4E2D'"), U'\u4E2D'},
            {utf8(u8"'\U0001F600'"), U'\U0001F600'},
            {"'\\U0001F600'", U'\U0001F600'},
            {"'\\xFF'", U'\u00FF'},
            {"'\\0'", U'\0'},
            {"'\\u0301'", U'\u0301'},
            {"'\\n'", U'\n'},
            {"'\\''", U'\''},
            {"r'\\'", U'\\'},
        };
        for (const auto& Entry : Cases)
        {
            SCOPED_TRACE(Entry.Source);
            const auto Buffer = lex(Entry.Source);
            ASSERT_NO_FATAL_FAILURE(expectKinds(Buffer, {TokenKind::CharLiteral}));
            EXPECT_EQ(Buffer.charValue(Buffer.tokens()[0]), Entry.Value);
        }
        for (const auto& Source : std::initializer_list<std::string>{"''", "r''", "'ab'", "r'\\n'", "'e\\u0301'", "'\\x414'", utf8(u8"'\U0001F1E8\U0001F1F3'")})
        {
            expectError(Source, DiagnosticKind::InvalidCharacterLength);
        }
        expectError("'\\uD83D\\uDE00'", DiagnosticKind::InvalidUnicodeScalar);
    }

    // Literal values remain unnormalized and decoded escapes are never reinterpreted as source.
    TEST_F(TokenizerTest, LiteralValuesAreNeitherNormalizedNorRelexed)
    {
        const auto Buffer = lex(R"ink("e\u0301" "\x5Cn" "\x22" "\x2F\x2A" "\x00")ink");
        ASSERT_NO_FATAL_FAILURE(expectKinds(Buffer, {TokenKind::StringLiteral, TokenKind::StringLiteral, TokenKind::StringLiteral, TokenKind::StringLiteral, TokenKind::StringLiteral}));
        EXPECT_EQ(Buffer.stringText(Buffer.tokens()[0]), utf8(u8"e\u0301"));
        EXPECT_EQ(Buffer.stringText(Buffer.tokens()[1]), "\\n");
        EXPECT_EQ(Buffer.stringText(Buffer.tokens()[2]), "\"");
        EXPECT_EQ(Buffer.stringText(Buffer.tokens()[3]), "/*");
        EXPECT_EQ(Buffer.stringText(Buffer.tokens()[4]), std::string(1, '\0'));
    }
} // namespace ink::frontend::tokenizer::test
