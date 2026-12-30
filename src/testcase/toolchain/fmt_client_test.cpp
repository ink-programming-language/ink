#include "../diagnostic_coverage.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/source/source_manager.h"
#include "ink/frontend/context.h"
#include "ink/frontend/preprocessor/preprocessor.h"
#include "ink/frontend/tokenizer/tokenizer.h"
#include "ink/toolchain/fmt/doc_ir.h"
#include "ink/toolchain/fmt/source_formatter.h"

#include "ink/core/support/file_update.h"
#include "ink/core/support/native_path.h"

#include <fstream>
#include <gtest/gtest.h>

namespace ink::toolchain::fmt::test
{
    // TOML string escapes and trailing comments are interpreted before formatter option validation.
    TEST(FmtClientTest, ParsesTypedConfigurationAndRejectsDuplicateKeys)
    {
        std::error_code Ec;
        const auto Temp = std::filesystem::temp_directory_path(Ec);
        ASSERT_FALSE(Ec);
        const auto Stage = core::createSiblingStage(Temp / "fmt");
        ASSERT_TRUE(Stage);
        const auto Path = *Stage / ".inkfmt.toml";
        const auto File = core::pathToUtf8(Path);
        ASSERT_TRUE(File);
        std::ofstream(Path) << "indent-width = 3\nbrace-style = \"all\\u006Dan\" # trailing\n";
        const auto Config = SourceFormatter::loadConfig(*File);
        ASSERT_TRUE(Config);
        EXPECT_EQ(Config->IndentWidth, 3U);
        std::ofstream(Path) << "use-tabs = true\nuse-tabs = false\n";
        EXPECT_FALSE(SourceFormatter::loadConfig(*File));
        EXPECT_TRUE(std::filesystem::remove(Path, Ec));
        EXPECT_TRUE(std::filesystem::remove(*Stage, Ec));
    }

    // Verify lossless Trivia collection in Tokenizer and inactive #if/#elif/#else byte range collection in Preprocessor.
    TEST(FmtClientTest, LosslessTriviaAndInactivePreprocessorRanges)
    {
        core::SourceManager Sources;
        core::CollectingDiagnosticConsumer Collector;
        core::DiagnosticEngine Diag(Sources);
        core::ScopedDiagnosticConsumer Sub(Diag, Collector);
        frontend::FrontendContext Frontend(Sources, Diag);

        const std::string Code =
            "/// Doc comment\n"
            "#if (feature.on)\n"
            "public func active() -> i32 { return 1; }\n"
            "#else\n"
            "public func inactive() -> i32 { return 2; }\n"
            "#endif\n";

        auto SrcId = Sources.tryAddSource("trivia.ink", Code);
        ASSERT_TRUE(SrcId.has_value());

        frontend::tokenizer::CollectingTriviaReceiver TriviaRec;
        frontend::tokenizer::TokenizeOptions TokOpts;
        TokOpts.Trivia = &TriviaRec;
        const auto TokBuf = frontend::tokenizer::tokenizeSource(Frontend, *SrcId, TokOpts);
        ASSERT_TRUE(TokBuf.succeeded());
        ASSERT_FALSE(TriviaRec.trivia().empty());
        EXPECT_EQ(TriviaRec.trivia().front().Kind, frontend::tokenizer::TriviaKind::LineComment);
        EXPECT_EQ(core::sourceTextInRange(Code, TriviaRec.trivia().front().Span), "/// Doc comment");

        frontend::preprocessor::PreprocessorStandardOptions PreOpts;
        PreOpts.FeatureEntries = {{"on", true}};
        auto Env = frontend::preprocessor::PreprocessorEnvironment::createStandard(PreOpts);
        ASSERT_TRUE(Env.has_value());

        frontend::preprocessor::CollectingInactiveRangeReceiver InactiveRec;
        frontend::preprocessor::PreprocessOptions PO;
        PO.InactiveRanges = &InactiveRec;
        const auto PreBuf = frontend::preprocessor::preprocess(Frontend, TokBuf, *Env, PO);
        ASSERT_TRUE(PreBuf.succeeded());
        ASSERT_EQ(InactiveRec.ranges().size(), 1U);
        const auto InactiveText = core::sourceTextInRange(Code, InactiveRec.ranges()[0]);
        EXPECT_NE(InactiveText.find("func inactive()"), std::string_view::npos);
        EXPECT_EQ(InactiveText.find("func active()"), std::string_view::npos);
    }

    // Verify Wadler-Lindig DocIrBuilder renders flat groups when within MaxLineWidth and breaks cleanly when exceeding MaxLineWidth.
    TEST(FmtClientTest, DocIrBuilderFlatAndBreakLayout)
    {
        DocIrBuilder Builder;
        const auto Body = Builder.group(Builder.concat({
            Builder.text("call("),
            Builder.indent(Builder.concat({
                Builder.softLine(),
                Builder.text("firstArg,"),
                Builder.line(),
                Builder.text("secondArg"),
            })),
            Builder.softLine(),
            Builder.text(")"),
        }));
        EXPECT_EQ(Builder.render(Body, 80U, 4U, false), "call(firstArg, secondArg)");
        EXPECT_EQ(Builder.render(Body, 15U, 4U, false), "call(\n    firstArg,\n    secondArg\n)");
    }

    // Verify SourceFormatter enforces lexical adjacency (- -x vs --x), SortImports (ordinary vs #if), TrailingCommaMultiline (ordinary vs lambda PrePruneOrdinal guard vs quote), unbalanced #if verbatim fallback, idempotence, and INK-L0002 on syntax errors.
    TEST(FmtClientTest, SourceFormatterSafetyGuardsTransformsAndIdempotence)
    {
        auto RunFormat = [](const std::string& Code, FormatConfig Cfg = {}, std::vector<core::Diagnostic>* OutDiags = nullptr)
        {
            core::SourceManager Sources;
            core::CollectingDiagnosticConsumer Collector;
            core::DiagnosticEngine Diag(Sources);
            core::ScopedDiagnosticConsumer Sub(Diag, Collector);
            const auto Src = Sources.tryAddSource("sample.ink", Code);
            EXPECT_TRUE(Src.has_value());
            const SourceFormatter Fmt(Cfg);
            auto Res = Fmt.formatSource(Sources, Diag, *Src);
            if (OutDiags != nullptr)
            {
                *OutDiags = Collector.takeDiagnostics();
            }
            return Res;
        };

        // 1. SortImports reorders plain top-level imports and preserves order inside #if.
        {
            const std::string Input =
                "import z;\n"
                "import a;\n"
                "#if (feature.x)\n"
                "import y;\n"
                "import b;\n"
                "#endif\n"
                "func f(x: i32) -> i32 {\n"
                "return - -x;\n"
                "}\n";
            const auto Res1 = RunFormat(Input);
            ASSERT_TRUE(Res1.Succeeded);
            EXPECT_TRUE(Res1.Changed);
            EXPECT_LT(Res1.FormattedUtf8.find("import a;"), Res1.FormattedUtf8.find("import z;"));
            EXPECT_LT(Res1.FormattedUtf8.find("import y;"), Res1.FormattedUtf8.find("import b;"));
            // Strict lexical adjacency: `- -x` MUST NEVER become `--x`!
            EXPECT_NE(Res1.FormattedUtf8.find("- -x"), std::string::npos);
            EXPECT_EQ(Res1.FormattedUtf8.find("--x"), std::string::npos);
            // Idempotence!
            const auto Res2 = RunFormat(Res1.FormattedUtf8);
            ASSERT_TRUE(Res2.Succeeded);
            EXPECT_FALSE(Res2.Changed);
            EXPECT_EQ(Res2.FormattedUtf8, Res1.FormattedUtf8);
        }

        // 2. TrailingCommaMultiline adds trailing comma on multiline call at end of file,
        //    but preserves list when a subsequent lambda-introducing token exists (PrePruneOrdinal guard)!
        {
            const std::string NoLambda =
                "func main() -> void {\n"
                "    call(\n"
                "        1,\n"
                "        2\n"
                "    );\n"
                "}\n";
            const auto ResNoLambda = RunFormat(NoLambda);
            ASSERT_TRUE(ResNoLambda.Succeeded);
            EXPECT_NE(ResNoLambda.FormattedUtf8.find("2,\n"), std::string::npos);

            const std::string WithLaterLambda =
                "func main() -> void {\n"
                "    call(\n"
                "        1,\n"
                "        2\n"
                "    );\n"
                "    var cb = lambda(x: i32) -> i32 { return x; };\n"
                "}\n";
            const auto ResLambda = RunFormat(WithLaterLambda);
            ASSERT_TRUE(ResLambda.Succeeded);
            EXPECT_EQ(ResLambda.FormattedUtf8.find("2,\n"), std::string::npos);
        }

        // 3. Unbalanced delimiter inside #if falls back cleanly without INK-L0002.
        {
            const std::string CondFrag =
                "func g() -> i32 {\n"
                "#if (feature.a)\n"
                "    return (1 + 2);\n"
                "#else\n"
                "    return 1 + 2);\n"
                "#endif\n"
                "}\n";
            std::vector<core::Diagnostic> Diags;
            const auto Res = RunFormat(CondFrag, {}, &Diags);
            ASSERT_TRUE(Res.Succeeded);
            EXPECT_TRUE(Diags.empty());
        }

        // 4. Genuine lexical/syntax error without #if rejects formatting with INK-L0002.
        {
            const std::string BadLex = "func broken() -> i32 { return 0b; }\n";
            std::vector<core::Diagnostic> Diags;
            const auto Res = RunFormat(BadLex, {}, &Diags);
            EXPECT_FALSE(Res.Succeeded);
            ASSERT_FALSE(Diags.empty());
            ink::test::expectDiagnostic(Diags.front(), core::DiagnosticKind::ToolFormatSyntaxError);
        }
    }

    // Verify range formatting preserves lines before the requested range even when full-file formatting changes their line count.
    TEST(FmtClientTest, RangeFormattingPreservesPrefixWhenEarlierLinesChangeLineCount)
    {
        core::SourceManager Sources;
        core::CollectingDiagnosticConsumer Sink;
        core::DiagnosticEngine Diags(Sources);
        core::ScopedDiagnosticConsumer Sub(Diags, Sink);

        const std::string Input =
            "func a()->i32{return 1;}\n"
            "func b(x:i32)->bool{\n"
            "return x==2;\n"
            "}\n";
        const auto SrcId = Sources.tryAddSource("range_shift.ink", Input);
        ASSERT_TRUE(SrcId.has_value());

        const std::size_t Line2Start = Input.find("func b");
        ASSERT_NE(Line2Start, std::string::npos);
        const core::SourceRange Range = core::SourceRange::fromByteOffsets(Line2Start, Input.size());

        SourceFormatter Formatter(FormatConfig{});
        const auto Res = Formatter.formatSource(Sources, Diags, *SrcId, Range);
        ASSERT_TRUE(Res.Succeeded);
        EXPECT_TRUE(Res.Changed);
        // Line 1 was outside the requested range and must remain verbatim.
        EXPECT_TRUE(Res.FormattedUtf8.starts_with("func a()->i32{return 1;}\n")) << Res.FormattedUtf8;
        // Lines 2..4 inside the range must be formatted.
        EXPECT_NE(Res.FormattedUtf8.find("func b(x: i32) -> bool"), std::string::npos) << Res.FormattedUtf8;
        EXPECT_NE(Res.FormattedUtf8.find("    return x == 2;"), std::string::npos) << Res.FormattedUtf8;
    }
} // namespace ink::toolchain::fmt::test
