#include "../core/support/environment_test_support.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/source/source_manager.h"
#include "ink/frontend/ast/ast_dumper.h"
#include "ink/frontend/context.h"
#include "ink/frontend/parser/parser.h"
#include "ink/frontend/preprocessor/preprocessor.h"
#include "ink/frontend/tokenizer/tokenizer.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ink::frontend::preprocessor::test
{
    using core::DiagnosticKind;
    using core::DiagnosticRelatedKind;
    using tokenizer::TokenKind;

    class PreprocessorTest : public testing::Test
    {
        protected:
            PreprocessorTest()
                : Context(Sources, DiagnosticEngine)
            {
                DiagnosticEngine.addConsumer(Diagnostics);
                Env.defineEnum("TargetOs", "windows");
                Env.defineEnum("TargetOs", "linux");
                Env.defineEnum("TargetOs", "macos");
                Env.defineEnum("BuildMode", "debug");
                Env.defineEnum("BuildMode", "release");
                Env.defineValue("target.os", PreprocessorValue(PreprocessorEnumValue{"TargetOs", "windows"}));
                Env.defineValue("build.mode", PreprocessorValue(PreprocessorEnumValue{"BuildMode", "debug"}));
                Env.defineValue("feature.simd", PreprocessorValue(true));
                Env.defineValue("feature.legacy", PreprocessorValue(false));
                Env.defineValue("config.level", PreprocessorValue(static_cast<std::int64_t>(2)));
                Env.defineValue("config.tag", PreprocessorValue(std::string("alpha")));
                Env.defineValue("ink.version", PreprocessorValue(core::Version(0, 2, 1)));
                Env.defineFunction("target.has_feature", [](std::span<const PreprocessorValue> Args) -> PreprocessorCallResult
                                   {
                                       if (Args.size() != 1U || !Args[0].isString())
                                       {
                                           return {std::nullopt, "target.has_feature() expects one string argument"};
                                       }
                                       const std::string& Feature = std::get<std::string>(Args[0].Storage);
                                       return {PreprocessorValue(Feature == "avx2" || Feature == "sse4"), {}};
                                   });
            }

            PreprocessedBuffer run(std::string Source)
            {
                Diagnostics.clear();
                const auto Lexed = tokenizer::tokenize(Context, std::move(Source));
                EXPECT_TRUE(Lexed.succeeded());
                return preprocess(Context, Lexed, Env);
            }

            core::SourceManager Sources;
            core::DiagnosticEngine DiagnosticEngine;
            FrontendContext Context;
            core::CollectingDiagnosticConsumer Diagnostics;
            PreprocessorEnvironment Env;
    };

    // Active #if, #elif, and #else chains emit only the first matching branch while preserving original token spans.
    TEST_F(PreprocessorTest, EvaluatesIfElifElseAndPreservesSourceRanges)
    {
        const std::string Source = "var a: i32 = 1;\n#if (target.os == TargetOs.linux)\nvar b: i32 = 2;\n#elif (target.os == TargetOs.windows)\nvar c: i32 = 3;\n#else\nvar d: i32 = 4;\n#endif\nvar e: i32 = 5;\n";
        const auto Output = run(Source);
        ASSERT_TRUE(Output.succeeded());
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        const auto Parsed = parser::parse(Context, Output);
        ASSERT_TRUE(Parsed.Succeeded);
        ASSERT_NE(Parsed.Root, nullptr);
        EXPECT_EQ(Parsed.Root->Items.size(), 3U);
        EXPECT_EQ(ast::dumpAst(*Parsed.Root), "(TranslationUnit (VarDecl var (Bind a : (NamedType i32) = (Int 1))) (VarDecl var (Bind c : (NamedType i32) = (Int 3))) (VarDecl var (Bind e : (NamedType i32) = (Int 5))))");
        // Verify source ranges still point to the original byte offsets in Source.
        const auto& FirstVarC = Output.tokens()[7];
        EXPECT_EQ(Output.raw(FirstVarC), "var");
        EXPECT_EQ(FirstVarC.Span.getBegin().getByteOffset(), Source.find("var c"));
    }

    // Condition expressions support logical operators, short-circuiting, ordered integer/version comparisons, membership, and builtin queries.
    TEST_F(PreprocessorTest, EvaluatesAllCondExprOperatorsAndShortCircuiting)
    {
        const auto Output = run("#if (feature.simd && target.has_feature(\"avx2\") && ink.version >= version(0, 2, 0) && ink.version < version(1, 0, 0) && target.os !in [TargetOs.linux, TargetOs.macos,] && config.level == 2 && -config.level == -2 && config.tag == \"alpha\" && (!feature.legacy || unknown.symbol_short_circuited))\nconst OK: i32 = 1;\n#endif\n#if (feature.legacy && unknown.never_evaluated)\nconst BAD: i32 = 2;\n#endif\n");
        ASSERT_TRUE(Output.succeeded());
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        const auto Parsed = parser::parse(Context, Output);
        ASSERT_TRUE(Parsed.Succeeded);
        EXPECT_EQ(ast::dumpAst(*Parsed.Root), "(TranslationUnit (VarDecl const (Bind OK : (NamedType i32) = (Int 1))))");
    }

    // Nested conditionals inside inactive branches skip semantic evaluation while still enforcing directive pairing and condition syntax.
    TEST_F(PreprocessorTest, InactiveNestedBranchesSkipSemanticEvaluation)
    {
        const auto Output = run("#if (false)\n#if (nonexistent.flag && nonexistent.fn(1, 2))\nconst SKIP1: i32 = 1;\n#elif (another.missing == 3)\nconst SKIP2: i32 = 2;\n#else\nconst SKIP3: i32 = 3;\n#endif\n#else\nconst KEPT: i32 = 4;\n#endif\n");
        ASSERT_TRUE(Output.succeeded());
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        const auto Parsed = parser::parse(Context, Output);
        ASSERT_TRUE(Parsed.Succeeded);
        EXPECT_EQ(ast::dumpAst(*Parsed.Root), "(TranslationUnit (VarDecl const (Bind KEPT : (NamedType i32) = (Int 4))))");
    }

    // Pruning tokens between two '?' tokens never merges them into '??', keeping original token identities intact.
    TEST_F(PreprocessorTest, PruningDoesNotMergeAdjacentTokens)
    {
        const auto Output = run("var x: ?#if (false)\ni32\n#endif\n?i32;");
        ASSERT_TRUE(Output.succeeded());
        std::size_t QuestionCount = 0;
        for (const auto& Entry : Output.tokens())
        {
            if (Entry.is(TokenKind::Question))
            {
                ++QuestionCount;
            }
            EXPECT_NE(Entry.Kind, TokenKind::NullCoalesce);
        }
        EXPECT_EQ(QuestionCount, 2U);
    }

    // Stray #elif, #else, #endif, #elif after #else, and unterminated #if sections report dedicated preprocessor diagnostics.
    TEST_F(PreprocessorTest, ReportsMalformedDirectiveStructure)
    {
        {
            const auto Output = run("#endif\n");
            EXPECT_FALSE(Output.succeeded());
            ASSERT_EQ(Diagnostics.diagnostics().size(), 1U);
            EXPECT_EQ(Diagnostics.diagnostics()[0].Kind, DiagnosticKind::PreprocessorUnexpectedDirective);
        }
        {
            const auto Output = run("#if (true)\n#else\n#elif (false)\n#endif\n");
            EXPECT_FALSE(Output.succeeded());
            ASSERT_FALSE(Diagnostics.diagnostics().empty());
            EXPECT_EQ(Diagnostics.diagnostics()[0].Kind, DiagnosticKind::PreprocessorUnexpectedDirective);
        }
        {
            const auto Output = run("#if (true)\nvar x: i32 = 1;\n");
            EXPECT_FALSE(Output.succeeded());
            ASSERT_EQ(Diagnostics.diagnostics().size(), 1U);
            EXPECT_EQ(Diagnostics.diagnostics()[0].Kind, DiagnosticKind::PreprocessorUnterminatedConditional);
            ASSERT_EQ(Diagnostics.diagnostics()[0].Related.size(), 1U);
            EXPECT_EQ(Diagnostics.diagnostics()[0].Related[0].Kind, DiagnosticRelatedKind::UnclosedPreprocessorDirective);
        }
    }

    // Condition type checks reject non-bool roots, chained comparisons, separated '! in', and mismatched list or comparison operand types.
    TEST_F(PreprocessorTest, ReportsConditionTypeAndSyntaxErrors)
    {
        {
            const auto Output = run("#if (config.level)\n#endif\n");
            EXPECT_FALSE(Output.succeeded());
            ASSERT_FALSE(Diagnostics.diagnostics().empty());
            EXPECT_EQ(Diagnostics.diagnostics()[0].Kind, DiagnosticKind::PreprocessorInvalidCondition);
        }
        {
            const auto Output = run("#if (1 == 1 == true)\n#endif\n");
            EXPECT_FALSE(Output.succeeded());
            ASSERT_FALSE(Diagnostics.diagnostics().empty());
            EXPECT_EQ(Diagnostics.diagnostics()[0].Kind, DiagnosticKind::PreprocessorExpectedToken);
        }
        {
            const auto Output = run("#if (target.os ! in [TargetOs.windows])\n#endif\n");
            EXPECT_FALSE(Output.succeeded());
            ASSERT_FALSE(Diagnostics.diagnostics().empty());
            EXPECT_EQ(Diagnostics.diagnostics()[0].Kind, DiagnosticKind::PreprocessorAdjacencyRequired);
        }
        {
            const auto Output = run("#if (target.os in [TargetOs.windows, BuildMode.debug])\n#endif\n");
            EXPECT_FALSE(Output.succeeded());
            ASSERT_FALSE(Diagnostics.diagnostics().empty());
            EXPECT_EQ(Diagnostics.diagnostics()[0].Kind, DiagnosticKind::PreprocessorInvalidCondition);
        }
        {
            const auto Output = run("#if (target.os < TargetOs.linux)\n#endif\n");
            EXPECT_FALSE(Output.succeeded());
            ASSERT_FALSE(Diagnostics.diagnostics().empty());
            EXPECT_EQ(Diagnostics.diagnostics()[0].Kind, DiagnosticKind::PreprocessorInvalidCondition);
        }
    }

    // Negative 64-bit signed minimum literal parses cleanly while out-of-range literals fail with a condition diagnostic.
    TEST_F(PreprocessorTest, HandlesSignedInt64BoundaryInConditions)
    {
        const auto Valid = run("#if (-9223372036854775808 < 0)\nconst MIN_OK: i32 = 1;\n#endif\n");
        ASSERT_TRUE(Valid.succeeded());
        EXPECT_TRUE(Diagnostics.diagnostics().empty());

        const auto Overflow = run("#if (9223372036854775808 == 0)\n#endif\n");
        EXPECT_FALSE(Overflow.succeeded());
        ASSERT_FALSE(Diagnostics.diagnostics().empty());
        EXPECT_EQ(Diagnostics.diagnostics()[0].Kind, DiagnosticKind::PreprocessorInvalidCondition);
    }

    // Preprocessing and parsing reject token buffers whose source buffer is not registered with the active context's SourceManager.
    TEST_F(PreprocessorTest, RejectsTokenBufferRegisteredWithDifferentSourceManager)
    {
        core::SourceManager OtherSources;
        core::DiagnosticEngine OtherDiagnostics;
        FrontendContext OtherContext(OtherSources, OtherDiagnostics);
        const auto ForeignLexed = tokenizer::tokenize(OtherContext, "const X: i32 = 42;\n");
        ASSERT_TRUE(ForeignLexed.succeeded());
        ASSERT_FALSE(ForeignLexed.isRegisteredWith(Sources));

        const auto Output = preprocess(Context, ForeignLexed, Env);
        EXPECT_FALSE(Output.succeeded());
        EXPECT_TRUE(Output.tokens().empty());
        EXPECT_FALSE(Output.isRegisteredWith(Sources));

        const auto ForeignPreprocessed = preprocess(OtherContext, ForeignLexed, Env);
        ASSERT_TRUE(ForeignPreprocessed.succeeded());
        ASSERT_TRUE(ForeignPreprocessed.isRegisteredWith(OtherSources));
        ASSERT_FALSE(ForeignPreprocessed.isRegisteredWith(Sources));

        const auto ParsedFromForeignPreprocessed = parser::parse(Context, ForeignPreprocessed);
        EXPECT_FALSE(ParsedFromForeignPreprocessed.Succeeded);
        EXPECT_EQ(ParsedFromForeignPreprocessed.Root, nullptr);
    }

    // Preprocessor nesting limits read INK_PREPROCESSOR_MAX_NESTING_DEPTH from config.def for conditionals, parenthesized expressions, and unary chains.
    TEST_F(PreprocessorTest, ObservesConfiguredMaxNestingDepth)
    {
        core::test::ScopedEnvironmentVariable NestingLimit("INK_PREPROCESSOR_MAX_NESTING_DEPTH");
        ASSERT_TRUE(NestingLimit.set("2"));

        const auto DeepConditional = run("#if (true)\n#if (true)\n#if (true)\nconst X: i32 = 1;\n#endif\n#endif\n#endif\n");
        EXPECT_FALSE(DeepConditional.succeeded());
        ASSERT_FALSE(Diagnostics.diagnostics().empty());
        EXPECT_EQ(Diagnostics.diagnostics()[0].Kind, DiagnosticKind::PreprocessorInvalidCondition);

        ASSERT_TRUE(NestingLimit.set("4"));
        const auto DeepNotChain = run("#if (!!!!true)\nconst X: i32 = 1;\n#endif\n");
        EXPECT_FALSE(DeepNotChain.succeeded());
        ASSERT_FALSE(Diagnostics.diagnostics().empty());
        EXPECT_EQ(Diagnostics.diagnostics()[0].Kind, DiagnosticKind::PreprocessorInvalidCondition);

        const auto DeepNegChain = run("#if (----1 == 1)\nconst X: i32 = 1;\n#endif\n");
        EXPECT_FALSE(DeepNegChain.succeeded());
        ASSERT_FALSE(Diagnostics.diagnostics().empty());
        EXPECT_EQ(Diagnostics.diagnostics()[0].Kind, DiagnosticKind::PreprocessorInvalidCondition);

        ASSERT_TRUE(NestingLimit.set("8"));
        const auto AllowedConditional = run("#if (true)\n#if (true)\n#if (true)\nconst X: i32 = 1;\n#endif\n#endif\n#endif\n");
        EXPECT_TRUE(AllowedConditional.succeeded());
        EXPECT_TRUE(Diagnostics.diagnostics().empty());

        const auto AllowedUnaryChain = run("#if (!!!!true && ---1 == -1)\nconst X: i32 = 1;\n#endif\n");
        EXPECT_TRUE(AllowedUnaryChain.succeeded());
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
    }
} // namespace ink::frontend::preprocessor::test
