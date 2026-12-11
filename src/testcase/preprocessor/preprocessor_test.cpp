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
                PreprocessorStandardOptions Options;
                Options.Target = target::TargetContext(target::PointerWidth::Bits64, target::ByteOrder::LittleEndian, target::TargetArch::X86_64, target::TargetOS::Windows);
                Options.Mode = BuildMode::Debug;
                Options.InkVersion = core::Version(0, 2, 1);
                Options.TargetFeatures = {"avx2", "sse4"};
                Options.Features.emplace("simd", true);
                Options.Features.emplace("legacy", false);
                Options.Configs.emplace("level", PreprocessorConfigValue(static_cast<std::int64_t>(2)));
                Options.Configs.emplace("tag", PreprocessorConfigValue(std::string("alpha")));
                Env = PreprocessorEnvironment::createStandard(Options);
            }

            PreprocessedBuffer run(std::string Source)
            {
                return runWith(std::move(Source), Env);
            }

            PreprocessedBuffer runWith(std::string Source, const PreprocessorEnvironment& Environment)
            {
                Diagnostics.clear();
                const auto Lexed = tokenizer::tokenize(Context, std::move(Source));
                EXPECT_TRUE(Lexed.succeeded());
                return preprocess(Context, Lexed, Environment);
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
        const std::string Source = "var a: i32 = 1;\n#if (target.os == TargetOS.Linux)\nvar b: i32 = 2;\n#elif (target.os == TargetOS.Windows)\nvar c: i32 = 3;\n#else\nvar d: i32 = 4;\n#endif\nvar e: i32 = 5;\n";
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
        const auto Output = run("#if (feature.simd && target.hasFeature(\"avx2\") && !target.hasFeature(\"neon\") && target.arch == TargetArch.X86_64 && target.pointerWidth == 64 && target.byteOrder == ByteOrder.LittleEndian && build.mode == BuildMode.Debug && ink.version >= version(0, 2, 0) && ink.version < version(1, 0, 0) && ink.version.major == 0 && ink.version.minor == 2 && ink.version.patch == 1 && target.os !in [TargetOS.Linux, TargetOS.MacOS,] && config.level == 2 && -config.level == -2 && config.tag == \"alpha\" && (!feature.legacy || unknown.symbol_short_circuited))\nconst OK: i32 = 1;\n#endif\n#if (feature.legacy && unknown.never_evaluated)\nconst BAD: i32 = 2;\n#endif\n");
        ASSERT_TRUE(Output.succeeded());
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        const auto Parsed = parser::parse(Context, Output);
        ASSERT_TRUE(Parsed.Succeeded);
        EXPECT_EQ(ast::dumpAst(*Parsed.Root), "(TranslationUnit (VarDecl const (Bind OK : (NamedType i32) = (Int 1))))");
    }

    // With an empty list, 'in' selects the #else branch and '!in' selects the #if branch.
    TEST_F(PreprocessorTest, EmptyListMembershipSelectsExpectedBranches)
    {
        const auto Output = run("#if (1 in [])\nInThen\n#else\nInElse\n#endif\n#if (1 !in [])\nNotInThen\n#else\nNotInElse\n#endif\n");
        ASSERT_TRUE(Output.succeeded());
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        const auto& Tokens = Output.tokens();
        ASSERT_EQ(Tokens.size(), 3U);
        EXPECT_EQ(Output.raw(Tokens[0]), "InElse");
        EXPECT_EQ(Output.raw(Tokens[1]), "NotInThen");
        EXPECT_TRUE(Tokens[2].is(TokenKind::EndOfFile));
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
            const auto Output = run("#if (target.os ! in [TargetOS.Windows])\n#endif\n");
            EXPECT_FALSE(Output.succeeded());
            ASSERT_FALSE(Diagnostics.diagnostics().empty());
            EXPECT_EQ(Diagnostics.diagnostics()[0].Kind, DiagnosticKind::PreprocessorAdjacencyRequired);
        }
        {
            const auto Output = run("#if (target.os in [TargetOS.Windows, BuildMode.Debug])\n#endif\n");
            EXPECT_FALSE(Output.succeeded());
            ASSERT_FALSE(Diagnostics.diagnostics().empty());
            EXPECT_EQ(Diagnostics.diagnostics()[0].Kind, DiagnosticKind::PreprocessorInvalidCondition);
        }
        {
            const auto Output = run("#if (target.os < TargetOS.Linux)\n#endif\n");
            EXPECT_FALSE(Output.succeeded());
            ASSERT_FALSE(Diagnostics.diagnostics().empty());
            EXPECT_EQ(Diagnostics.diagnostics()[0].Kind, DiagnosticKind::PreprocessorInvalidCondition);
        }
        {
            const auto Output = run("#if (target.os == TargetOS.Macos)\n#endif\n");
            EXPECT_FALSE(Output.succeeded());
            ASSERT_FALSE(Diagnostics.diagnostics().empty());
            EXPECT_EQ(Diagnostics.diagnostics()[0].Kind, DiagnosticKind::PreprocessorInvalidCondition);
        }
        {
            const auto Output = run("#if (target.hasFeature(1))\n#endif\n");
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

        const auto NegationOverflow = run("#if (-(-9223372036854775808) == 0)\n#endif\n");
        EXPECT_FALSE(NegationOverflow.succeeded());
        ASSERT_FALSE(Diagnostics.diagnostics().empty());
        EXPECT_EQ(Diagnostics.diagnostics()[0].Kind, DiagnosticKind::PreprocessorInvalidCondition);
    }

    // Standard environment construction injects canonical TargetContext enums, version components, and build modes for InkVM and native targets.
    TEST_F(PreprocessorTest, StandardEnvironmentPopulatesTargetContextAndVersionSymbols)
    {
        const auto InkVMEnv = PreprocessorEnvironment::createStandard(target::TargetContext::inkVM(), BuildMode::Release, core::Version(1, 3, 5));
        const auto InkVMOut = runWith("#if (target.os == TargetOS.None && target.arch == TargetArch.InkVM && target.pointerWidth == 64 && target.byteOrder == ByteOrder.LittleEndian && build.mode == BuildMode.Release && !target.hasFeature(\"avx2\") && ink.version == version(1, 3, 5) && ink.version.major == 1 && ink.version.minor == 3 && ink.version.patch == 5)\nconst INK_VM_OK: i32 = 1;\n#endif\n", InkVMEnv);
        ASSERT_TRUE(InkVMOut.succeeded());
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        const auto InkVMParsed = parser::parse(Context, InkVMOut);
        ASSERT_TRUE(InkVMParsed.Succeeded);
        EXPECT_EQ(ast::dumpAst(*InkVMParsed.Root), "(TranslationUnit (VarDecl const (Bind INK_VM_OK : (NamedType i32) = (Int 1))))");

        const target::TargetContext MacArmTarget(target::PointerWidth::Bits64, target::ByteOrder::LittleEndian, target::TargetArch::AArch64, target::TargetOS::MacOS);
        const auto MacArmEnv = PreprocessorEnvironment::createStandard(MacArmTarget);
        const auto MacArmOut = runWith("#if (target.os == TargetOS.MacOS && target.arch == TargetArch.AArch64 && target.os !in [TargetOS.Windows, TargetOS.Linux, TargetOS.Unknown, TargetOS.None] && target.arch !in [TargetArch.X86, TargetArch.X86_64, TargetArch.Unknown, TargetArch.InkVM] && build.mode == BuildMode.Debug)\nconst MAC_ARM_OK: i32 = 2;\n#endif\n", MacArmEnv);
        ASSERT_TRUE(MacArmOut.succeeded());
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        const auto MacArmParsed = parser::parse(Context, MacArmOut);
        ASSERT_TRUE(MacArmParsed.Succeeded);
        EXPECT_EQ(ast::dumpAst(*MacArmParsed.Root), "(TranslationUnit (VarDecl const (Bind MAC_ARM_OK : (NamedType i32) = (Int 2))))");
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
