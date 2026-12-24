#ifndef INK_TESTCASE_TOKENIZER_TEST_SUPPORT_H
#define INK_TESTCASE_TOKENIZER_TEST_SUPPORT_H

#include "../frontend_test_support.h"
#include "ink/core/diagnostic/diagnostic_formatter.h"
#include "ink/frontend/tokenizer/unicode.h"

#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>

namespace ink::frontend::tokenizer::test
{
    using core::DiagnosticKind;
    using frontend::test::utf8;

    class TokenizerTest : public frontend::test::FrontendTestFixture
    {
        protected:
            TokenizedBuffer lex(std::string Source)
            {
                Diagnostics.clear();
                return frontend::test::tokenizeMemory(Context, std::move(Source));
            }

            void expectKinds(const TokenizedBuffer& Buffer, std::initializer_list<TokenKind> Expected)
            {
                ASSERT_TRUE(Buffer.succeeded());
                EXPECT_TRUE(Diagnostics.diagnostics().empty());
                ASSERT_EQ(Buffer.tokens().size(), Expected.size() + 1);
                std::size_t Index = 0;
                std::size_t PreviousEnd = 0;
                for (const TokenKind Kind : Expected)
                {
                    const Token& Entry = Buffer.tokens()[Index++];
                    EXPECT_EQ(Entry.Kind, Kind) << Index;
                    ASSERT_TRUE(Entry.Span.isValid());
                    EXPECT_GE(Entry.Span.getBegin().getByteOffset(), PreviousEnd);
                    EXPECT_GT(Entry.getLength(), 0U);
                    PreviousEnd = Entry.Span.getEnd().getByteOffset();
                    EXPECT_EQ(Buffer.raw(Entry), std::string_view(Buffer.source()).substr(Entry.getLocation().getByteOffset(), Entry.getLength()));
                }
                const Token& End = Buffer.tokens().back();
                EXPECT_EQ(End.Kind, TokenKind::EndOfFile);
                EXPECT_EQ(End.Span, core::SourceRange::fromByteOffsets(Buffer.source().size(), Buffer.source().size()));
                EXPECT_TRUE(End.Span.empty());
                EXPECT_TRUE(Buffer.raw(End).empty());
            }

            void expectError(std::string Source, DiagnosticKind Kind)
            {
                SCOPED_TRACE(Source);
                const auto Buffer = lex(std::move(Source));
                ASSERT_FALSE(Buffer.succeeded());
                ASSERT_EQ(Diagnostics.diagnostics().size(), 1U);
                const core::Diagnostic& Entry = Diagnostics.diagnostics().front();
                ::ink::test::expectDiagnostic(Entry, Kind);
                EXPECT_EQ(Entry.Source, Buffer.sourceId());
                EXPECT_TRUE(Entry.Span.isValid());
                EXPECT_LE(Entry.Span.getEnd().getByteOffset(), Buffer.source().size());
                EXPECT_EQ(core::diagnosticDomain(Kind), core::DiagnosticDomain::Tokenizer);
                EXPECT_EQ(core::diagnosticDefaultSeverity(Kind), core::DiagnosticSeverity::Error);
                EXPECT_FALSE(core::DiagnosticFormatter{}.format(Entry).Message.empty());
                if (Kind == DiagnosticKind::InvalidUtf8 || Kind == DiagnosticKind::UnexpectedBom || Kind == DiagnosticKind::NullInSource)
                {
                    EXPECT_TRUE(Buffer.tokens().empty());
                }
                for (const Token& Token : Buffer.tokens())
                {
                    EXPECT_NE(Token.Kind, TokenKind::EndOfFile);
                }
            }

            void expectErrorAt(std::string Source, DiagnosticKind Kind, std::size_t Begin, std::size_t End)
            {
                expectError(std::move(Source), Kind);
                ASSERT_EQ(Diagnostics.diagnostics().size(), 1U);
                EXPECT_EQ(Diagnostics.diagnostics().front().Span, core::SourceRange::fromByteOffsets(Begin, End));
            }
    };
} // namespace ink::frontend::tokenizer::test

#endif
