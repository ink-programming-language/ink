#include "../../lib/core/source/source_registration.h"
#include "../../lib/frontend/tokenizer/tokenizer_internal.h"
#include "../diagnostic_coverage.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/frontend/tokenizer/unicode.h"
#include "tokenizer_test_support.h"

namespace ink::frontend::tokenizer::test
{
    using TokenizerDeathTest = TokenizerTest;

    // NFC and literal decoding never move byte ranges or alter retained source bytes.
    TEST_F(TokenizerTest, OriginalByteRangesSurviveAllTransformations)
    {
        const std::string Source = utf8(u8"e\u0301 r\"x\\\" \"\"\"a\r\nb\rc\"\"\" '\\xFF'");
        const auto Buffer = lex(Source);
        expectKinds(Buffer, {TokenKind::Identifier, TokenKind::StringLiteral, TokenKind::StringLiteral, TokenKind::CharLiteral});
        ASSERT_EQ(Buffer.tokens().size(), 5U);
        EXPECT_EQ(Buffer.source(), Source);
        EXPECT_EQ(Buffer.tokens()[0].Span, core::SourceRange::fromByteOffsets(0, 3));
        EXPECT_EQ(Buffer.identifierText(Buffer.tokens()[0]), utf8(u8"\u00E9"));
        EXPECT_EQ(Buffer.raw(Buffer.tokens()[1]), "r\"x\\\"");
        EXPECT_EQ(Buffer.stringText(Buffer.tokens()[1]), "x\\");
        EXPECT_EQ(Buffer.raw(Buffer.tokens()[2]), "\"\"\"a\r\nb\rc\"\"\"");
        EXPECT_EQ(Buffer.stringText(Buffer.tokens()[2]), "a\nb\nc");
        EXPECT_EQ(Buffer.raw(Buffer.tokens()[3]), "'\\xFF'");
        EXPECT_EQ(Buffer.charValue(Buffer.tokens()[3]), U'\u00FF');
    }

    // Source ownership survives tokenization and source IDs remain context-specific.
    TEST_F(TokenizerTest, RegisteredBuffersAndLineNumbers)
    {
        const auto Id = Sources.tryAddSource("sample.ink", "a\r\nb\rc\nd");
        ASSERT_TRUE(Id);
        const auto Buffer = tokenizeSource(Context, *Id);
        ASSERT_NO_FATAL_FAILURE(expectKinds(Buffer, {TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier, TokenKind::Identifier}));
        EXPECT_EQ(Buffer.sourceName(), "sample.ink");
        EXPECT_EQ(Buffer.sourceId(), *Id);
        EXPECT_TRUE(Buffer.isRegisteredWith(Sources));
        ASSERT_NE(Buffer.sourceBuffer(), nullptr);
        EXPECT_EQ(Buffer.sourceBuffer()->lineStarts(), (std::vector<std::size_t>{0, 3, 5, 7}));
        EXPECT_EQ(Buffer.sourceBuffer()->lineNumber(0), 1U);
        EXPECT_EQ(Buffer.sourceBuffer()->lineNumber(2), 1U);
        EXPECT_EQ(Buffer.sourceBuffer()->lineNumber(3), 2U);
        EXPECT_EQ(Buffer.sourceBuffer()->lineNumber(5), 3U);
        EXPECT_EQ(Buffer.sourceBuffer()->lineNumber(8), 4U);
        core::SourceManager Other;
        EXPECT_FALSE(Buffer.isRegisteredWith(Other));
        Token Invalid;
        EXPECT_EQ(Invalid.getLength(), 0U);
        EXPECT_TRUE(Buffer.raw(Invalid).empty());
        Invalid.Span = core::SourceRange::fromByteOffsets(0, 999);
        EXPECT_TRUE(Buffer.raw(Invalid).empty());
    }

    // A registered line table, including a zero-byte one, cannot be read as an empty source file.
    TEST_F(TokenizerTest, DistinguishesSourcelessLineTablesFromEmptyText)
    {
        for (const std::size_t Length : {0U, 30U})
        {
            const auto Id = Sources.addSourcelessLineTableBuffer("dep.ink", Length, {0U});
            ASSERT_TRUE(Id.has_value());
            const auto Buffer = tokenizeSource(Context, *Id);
            EXPECT_FALSE(Buffer.succeeded());
            EXPECT_EQ(Buffer.sourceId(), *Id);
            EXPECT_TRUE(Buffer.tokens().empty());
        }
        const auto Registered = Sources.tryAddSource("empty.ink", "");
        ASSERT_TRUE(Registered);
        const auto Empty = tokenizeSource(Context, *Registered);
        expectKinds(Empty, {});
    }

    // An unknown source ID prints an ICE and terminates before returning a token buffer.
    TEST_F(TokenizerDeathTest, UnregisteredSourceReportsFailure)
    {
        INK_ASSERT_ICE(tokenizeSource(Context, {}), TokenizerSourceNotFound, ::testing::ContainsRegex("internal compiler error\\[INK-T0021\\]"));
    }

    // A buffer owns its source and decoded payload after its source manager and frontend context are destroyed.
    TEST(TokenizerSourceLocationTest, BufferOutlivesContext)
    {
        const auto Buffer = []()
        {
            core::SourceManager Sources;
            core::DiagnosticEngine DiagnosticEngine;
            frontend::FrontendContext Context(Sources, DiagnosticEngine);
            return frontend::test::tokenizeMemory(Context, utf8(u8"e\u0301 \"\\x00\""));
        }();
        ASSERT_TRUE(Buffer.succeeded());
        EXPECT_EQ(Buffer.source(), utf8(u8"e\u0301 \"\\x00\""));
        EXPECT_EQ(Buffer.identifierText(Buffer.tokens()[0]), utf8(u8"\u00E9"));
        EXPECT_EQ(Buffer.stringText(Buffer.tokens()[1]), std::string(1, '\0'));
    }

    // Every emitted token including EndOfFile receives a sequential zero-based PrePruneOrdinal while default tokens carry InvalidPrePruneOrdinal.
    TEST_F(TokenizerTest, TokensCarrySequentialPrePruneOrdinals)
    {
        const Token DefaultToken;
        EXPECT_EQ(DefaultToken.PrePruneOrdinal, Token::InvalidPrePruneOrdinal);
        EXPECT_EQ(Token::InvalidPrePruneOrdinal, 0xFFFF'FFFFU);

        const auto Buffer = lex("const X: i32 = 1;");
        ASSERT_TRUE(Buffer.succeeded());
        ASSERT_EQ(Buffer.tokens().size(), 8U);
        for (std::size_t Index = 0; Index < Buffer.tokens().size(); ++Index)
        {
            EXPECT_EQ(Buffer.tokens()[Index].PrePruneOrdinal, static_cast<std::uint32_t>(Index));
        }
        EXPECT_EQ(Buffer.tokens().back().Kind, TokenKind::EndOfFile);
        EXPECT_EQ(Buffer.tokens().back().PrePruneOrdinal, 7U);
    }

    // Pre-registration length checks allow MaxByteOffset (registering once), reject MaxByteOffset + 1 without registering, and increment sourceCount on real inputs.
    TEST_F(TokenizerTest, PreRegistrationSourceLengthBoundary)
    {
        EXPECT_EQ(Sources.sourceCount(), 0U);

        std::size_t Registrations = 0;
        const auto Register = [&]()
        {
            ++Registrations;
            return Sources.tryAddSource("<registration-probe>", "");
        };
        const auto AtLimit = core::detail::registerSourceText(core::SourceLocation::MaxByteOffset, Register);
        ASSERT_TRUE(AtLimit.has_value());
        EXPECT_EQ(Registrations, 1U);
        EXPECT_NE(Sources.findSource(*AtLimit), nullptr);
        EXPECT_EQ(Sources.sourceCount(), 1U);

        Registrations = 0;
        const auto OverLimit = core::detail::registerSourceText(core::SourceLocation::MaxByteOffset + 1U, Register);
        ASSERT_FALSE(OverLimit.has_value());
        EXPECT_EQ(OverLimit.error().Kind, core::SourceRegistrationErrorKind::SourceTooLarge);
        EXPECT_EQ(OverLimit.error().ByteLength, core::SourceLocation::MaxByteOffset + 1U);
        const auto Rejected = detail::tokenizeRegisteredSource(Context, OverLimit, {});
        ASSERT_FALSE(Rejected.has_value());
        EXPECT_EQ(Rejected.error().Kind, OverLimit.error().Kind);
        EXPECT_EQ(Rejected.error().ByteLength, OverLimit.error().ByteLength);
        EXPECT_EQ(Rejected.error().MaxByteLength, core::SourceLocation::MaxByteOffset);
        EXPECT_EQ(Rejected.error().Message, OverLimit.error().Message);
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        EXPECT_EQ(Registrations, 0U);
        EXPECT_EQ(Sources.sourceCount(), 1U);

        const auto RealResult = tryTokenize(Context, "const OK: i32 = 1;");
        ASSERT_TRUE(RealResult.has_value());
        EXPECT_TRUE(RealResult->succeeded());
        EXPECT_EQ(Sources.sourceCount(), 2U);
    }

    // Injecting an over-limit length into Scanner::validateSource triggers the internal INK-T0022 invariant ICE in an isolated death test.
    TEST_F(TokenizerDeathTest, InternalSourceLengthInvariantReportsICE)
    {
        const auto Id = Sources.tryAddSource("synthetic.ink", "a");
        ASSERT_TRUE(Id);
        const auto Source = Sources.findSource(*Id);
        ASSERT_NE(Source, nullptr);
        INK_ASSERT_ICE(detail::scanForTesting(*Source, DiagnosticEngine, core::SourceLocation::MaxByteOffset + 1U, unicode::normalizeNfc), SourceTooLarge, ::testing::ContainsRegex("internal compiler error\\[INK-T0022\\]"));
    }

    // Failed NFC conversion of a valid identifier or directive is fatal on the real scanner path.
    TEST_F(TokenizerDeathTest, NormalizationFailureReportsICE)
    {
        core::DiagnosticEngine AttachedDiagnostics(Sources);
        const auto FailNormalization = +[](std::string_view, std::string&)
        {
            return false;
        };
        for (const char* Text : {"  name", "  #if"})
        {
            const auto Id = Sources.tryAddSource("normalization.ink", Text);
            ASSERT_TRUE(Id);
            const auto Source = Sources.findSource(*Id);
            ASSERT_NE(Source, nullptr);
            INK_ASSERT_ICE(detail::scanForTesting(*Source, AttachedDiagnostics, Source->byteLength(), *FailNormalization), NormalizationFailed, ::testing::ContainsRegex("normalization.ink:1:3: internal compiler error\\[INK-T0020\\]: could not normalize the identifier to NFC"));
        }
    }
} // namespace ink::frontend::tokenizer::test
