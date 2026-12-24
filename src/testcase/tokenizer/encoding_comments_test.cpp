#include "tokenizer_test_support.h"

namespace ink::frontend::tokenizer::test
{
    // Empty input and each supported physical newline yield exactly one zero-length EOF.
    TEST_F(TokenizerTest, EmptyInputWhitespaceAndPhysicalNewlines)
    {
        for (const std::string Source : {"", " ", "\t", "\n", "\r\n", "\r", " \t\r\n\r\n\r"})
        {
            SCOPED_TRACE(Source);
            expectKinds(lex(Source), {});
        }
        expectKinds(lex("a\r\nb\rc\nd\t e"), {TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier});
    }

    // Unsupported whitespace, formatting marks, backslashes and punctuation never disappear.
    TEST_F(TokenizerTest, InvalidCharactersOutsideLiterals)
    {
        for (const char32_t Scalar : {U'\v', U'\f', U'\u0085', U'\u00A0', U'\u1680', U'\u2000', U'\u2028', U'\u2029', U'\u3000', U'\uFEFF', U'\\', U'`', U'\u0301', U'\U0001F600'})
        {
            expectError(" " + utf8(Scalar), DiagnosticKind::InvalidCharacter);
        }
        expectError("\\\n", DiagnosticKind::InvalidCharacter);
    }

    // Invalid UTF-8 is rejected in every lexical region, including raw literals and both comment forms.
    TEST_F(TokenizerTest, StrictUtf8InEveryRegion)
    {
        const std::string InvalidSequences[] = {
            "\x80",
            "\xBF",
            "\xC0\x80",
            "\xC1\xBF",
            "\xC2",
            "\xE0\x80\x80",
            "\xE2\x82",
            "\xED\xA0\x80",
            "\xED\xBF\xBF",
            "\xF0\x80\x80\x80",
            "\xF0\x9F\x98",
            "\xF4\x90\x80\x80",
            "\xF5\x80\x80\x80",
            "\xFE",
            "\xFF",
        };
        for (const auto& Bytes : InvalidSequences)
        {
            for (const std::string_view Prefix : {"", "\"", "r\"", "\"\"\"", "r\"\"\"", "'", "r'", "//", "/*", "ok "})
            {
                const auto Source = std::string(Prefix) + Bytes;
                expectErrorAt(Source, DiagnosticKind::InvalidUtf8, Prefix.size(), Source.size());
                expectErrorAt(Source + "A", DiagnosticKind::InvalidUtf8, Prefix.size(), Source.size());
            }
        }
    }

    // Raw NUL is forbidden everywhere while a leading BOM is rejected before scanning.
    TEST_F(TokenizerTest, GlobalNullAndBomRestrictions)
    {
        expectErrorAt("\xEF\xBB\xBF", DiagnosticKind::UnexpectedBom, 0U, 3U);
        expectErrorAt("\xEF\xBB\xBF\"a\"", DiagnosticKind::UnexpectedBom, 0U, 3U);
        for (const std::string_view Prefix : {"", "\"", "r\"", "\"\"\"", "r\"\"\"", "'", "r'", "//", "/*", "ok "})
        {
            const auto Source = std::string(Prefix) + '\0';
            expectErrorAt(Source, DiagnosticKind::NullInSource, Prefix.size(), Source.size());
            expectErrorAt(Source + "tail", DiagnosticKind::NullInSource, Prefix.size(), Source.size());
        }
    }

    // Global validation precedes scanning, even if a complete token and a lexical error precede the offending bytes.
    TEST_F(TokenizerTest, GlobalValidationSuppressesCompletedTokensAndEarlierLexicalErrors)
    {
        expectErrorAt("ok \xE2\x82X", DiagnosticKind::InvalidUtf8, 3U, 5U);
        expectErrorAt("ok ? \xE2\x82X", DiagnosticKind::InvalidUtf8, 5U, 7U);
        expectErrorAt(std::string("ok ? ") + '\0' + "\xFF", DiagnosticKind::NullInSource, 5U, 6U);
        expectErrorAt("\xEF\xBB\xBF\xFF", DiagnosticKind::UnexpectedBom, 0U, 3U);
    }

    // Valid Unicode controls and noncharacters are legal content except for raw NUL and a file-leading BOM.
    TEST_F(TokenizerTest, UnicodeContentHasNoExtraInvisibleCharacterBan)
    {
        const std::string Content = utf8(0xFEFF) + utf8(0x0001) + utf8(0xFFFF) + utf8(0x10FFFF);
        auto Buffer = lex("\"" + Content + "\"");
        ASSERT_NO_FATAL_FAILURE(expectKinds(Buffer, {TokenKind::StringLiteral}));
        EXPECT_EQ(Buffer.stringText(Buffer.tokens()[0]), Content);
        expectKinds(lex("/*" + Content + "*/"), {});
        expectKinds(lex("//" + Content), {});
        expectKinds(lex("'" + utf8(0xFEFF) + "'"), {TokenKind::CharLiteral});
    }

    // Comments are separators, line comments stop at all physical newline forms, and backslashes do not continue them.
    TEST_F(TokenizerTest, CommentsAreSkippedWithoutJoiningNeighbors)
    {
        expectKinds(lex("a/**/b // ignored\\\r\nc//ignored\rd//ignored\ne"), {TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier});
        expectKinds(lex("a// end of file"), {TokenKind::Identifier});
        expectKinds(lex("1/**/2"), {TokenKind::IntegerLiteral, TokenKind::IntegerLiteral});
        expectKinds(lex("+/**/+"), {TokenKind::Plus, TokenKind::Plus});
    }

    // The first closing delimiter ends a block comment even if its body contains another opener.
    TEST_F(TokenizerTest, BlockCommentsNeverNest)
    {
        expectKinds(lex("/* outer /* inner */ name */"), {TokenKind::Identifier, TokenKind::Star, TokenKind::Slash});
        expectKinds(lex("/**/ /***/ /*//\r\n*/"), {});
        for (const auto& Source : {"/*", "/*/", "/* abc", "/* /* */ /*"})
        {
            expectError(Source, DiagnosticKind::UnterminatedBlockComment);
        }
    }

    // Comment delimiters inside literals remain ordinary literal content.
    TEST_F(TokenizerTest, LiteralContentsDoNotStartComments)
    {
        const auto Buffer = lex("\"// /* */\" r\"/*\" '/'");
        ASSERT_NO_FATAL_FAILURE(expectKinds(Buffer, {TokenKind::StringLiteral, TokenKind::StringLiteral, TokenKind::CharLiteral}));
        EXPECT_EQ(Buffer.stringText(Buffer.tokens()[0]), "// /* */");
    }

    // Optional per-request line comment collection records exact LINE_COMMENT byte ranges across line endings, respects lexical stop positions, and leaves tokens and PrePruneOrdinal identical.
    TEST_F(TokenizerTest, OptionalLineCommentCollectionTracksExactRangesAndStopBoundaries)
    {
        const std::string SourceText = "/// doc\r\nvar x = \"// str\"; /* // block */ // mid\rvar y = r\"// raw\"; // tail";
        const auto SourceId = Sources.tryAddSource("comments.ink", SourceText);
        ASSERT_TRUE(SourceId);

        const auto DefaultBuffer = tokenizeSource(Context, *SourceId);
        ASSERT_TRUE(DefaultBuffer.succeeded());
        EXPECT_TRUE(Diagnostics.diagnostics().empty());

        CollectingLineCommentReceiver Receiver;
        const auto CollectedBuffer = tokenizeSource(Context, *SourceId, TokenizeOptions{&Receiver});
        ASSERT_TRUE(CollectedBuffer.succeeded());
        EXPECT_TRUE(Diagnostics.diagnostics().empty());

        ASSERT_EQ(CollectedBuffer.tokens().size(), DefaultBuffer.tokens().size());
        for (std::size_t Index = 0; Index < DefaultBuffer.tokens().size(); ++Index)
        {
            EXPECT_EQ(CollectedBuffer.tokens()[Index].Kind, DefaultBuffer.tokens()[Index].Kind);
            EXPECT_EQ(CollectedBuffer.tokens()[Index].Span, DefaultBuffer.tokens()[Index].Span);
            EXPECT_EQ(CollectedBuffer.tokens()[Index].PrePruneOrdinal, DefaultBuffer.tokens()[Index].PrePruneOrdinal);
        }

        ASSERT_EQ(Receiver.comments().size(), 3U);
        EXPECT_EQ(Receiver.comments()[0].Source, *SourceId);
        EXPECT_EQ(SourceText.substr(Receiver.comments()[0].Span.getBegin().getByteOffset(), Receiver.comments()[0].Span.size()), "/// doc");
        EXPECT_EQ(Receiver.comments()[1].Source, *SourceId);
        EXPECT_EQ(SourceText.substr(Receiver.comments()[1].Span.getBegin().getByteOffset(), Receiver.comments()[1].Span.size()), "// mid");
        EXPECT_EQ(Receiver.comments()[2].Source, *SourceId);
        EXPECT_EQ(SourceText.substr(Receiver.comments()[2].Span.getBegin().getByteOffset(), Receiver.comments()[2].Span.size()), "// tail");
        const auto TakenComments = Receiver.takeComments();
        EXPECT_EQ(TakenComments.size(), 3U);
        EXPECT_TRUE(Receiver.comments().empty());
        Receiver.onLineComment(*SourceId, core::SourceRange::fromByteOffsets(0U, 3U));
        EXPECT_EQ(Receiver.comments().size(), 1U);
        Receiver.clear();
        EXPECT_TRUE(Receiver.comments().empty());

        // Global validation failure delivers zero line comment records.
        const std::string GlobalFailText = "// before\n\xFF // after";
        const auto GlobalFailId = Sources.tryAddSource("bad_utf8.ink", GlobalFailText);
        ASSERT_TRUE(GlobalFailId);
        CollectingLineCommentReceiver GlobalFailReceiver;
        Diagnostics.clear();
        const auto GlobalFailBuf = tokenizeSource(Context, *GlobalFailId, TokenizeOptions{&GlobalFailReceiver});
        EXPECT_FALSE(GlobalFailBuf.succeeded());
        EXPECT_TRUE(GlobalFailReceiver.comments().empty());
        ASSERT_EQ(Diagnostics.diagnostics().size(), 1U);
        EXPECT_EQ(Diagnostics.diagnostics()[0].Kind, DiagnosticKind::InvalidUtf8);

        // Mid-scan failure delivers only line comments recognized before the stopping lexical error.
        const std::string MidFailText = "// first\nvar x = 12abc; // ignored after error\n";
        const auto MidFailId = Sources.tryAddSource("mid_fail.ink", MidFailText);
        ASSERT_TRUE(MidFailId);
        CollectingLineCommentReceiver MidFailReceiver;
        Diagnostics.clear();
        const auto MidFailDefault = tokenizeSource(Context, *MidFailId);
        const auto DefaultDiags = Diagnostics.diagnostics();
        Diagnostics.clear();
        const auto MidFailCollected = tokenizeSource(Context, *MidFailId, TokenizeOptions{&MidFailReceiver});
        EXPECT_FALSE(MidFailCollected.succeeded());
        ASSERT_EQ(MidFailCollected.tokens().size(), MidFailDefault.tokens().size());
        EXPECT_EQ(Diagnostics.diagnostics(), DefaultDiags);
        ASSERT_EQ(MidFailReceiver.comments().size(), 1U);
        EXPECT_EQ(MidFailReceiver.comments()[0].Source, *MidFailId);
        EXPECT_EQ(MidFailText.substr(MidFailReceiver.comments()[0].Span.getBegin().getByteOffset(), MidFailReceiver.comments()[0].Span.size()), "// first");
    }
} // namespace ink::frontend::tokenizer::test
