#include "../core/support/environment_test_support.h"
#include "ink/core/config/request_config.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/diagnostic/diagnostic_formatter.h"
#include "ink/core/source/source_manager.h"
#include "ink/frontend/ast/ast_dumper.h"
#include "ink/frontend/context.h"
#include "ink/frontend/parser/parser.h"
#include "ink/frontend/preprocessor/preprocessor.h"
#include "ink/frontend/tokenizer/tokenizer.h"

#include <gtest/gtest.h>

#include <atomic>
#include <cstdint>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace ink::frontend::preprocessor::test
{
    using core::DiagnosticKind;
    using core::DiagnosticRelatedKind;
    using tokenizer::TokenKind;

    namespace
    {
        std::string utf8(const char8_t* Text)
        {
            return std::string(reinterpret_cast<const char*>(Text));
        }
    } // namespace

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
                auto Created = PreprocessorEnvironment::createStandard(Options);
                EXPECT_TRUE(Created.has_value());
                if (Created.has_value())
                {
                    Env = std::move(*Created);
                }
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

    // Active #if, #elif, and #else chains emit only the first matching branch while preserving original token spans and PrePruneOrdinals.
    TEST_F(PreprocessorTest, EvaluatesIfElifElseAndPreservesSourceRangesAndOrdinals)
    {
        const std::string Source = "var a: i32 = 1;\n#if (target.os == TargetOS.Linux)\nvar b: i32 = 2;\n#elif (target.os == TargetOS.Windows)\nvar c: i32 = 3;\n#else\nvar d: i32 = 4;\n#endif\nvar e: i32 = 5;\n";
        const auto Lexed = tokenizer::tokenize(Context, Source);
        ASSERT_TRUE(Lexed.succeeded());
        const auto Output = preprocess(Context, Lexed, Env);
        ASSERT_TRUE(Output.succeeded());
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        const auto Parsed = parser::parse(Context, Output);
        ASSERT_TRUE(Parsed.Succeeded);
        ASSERT_NE(Parsed.Root, nullptr);
        EXPECT_EQ(Parsed.Root->Items.size(), 3U);
        EXPECT_EQ(ast::dumpAst(*Parsed.Root), "(TranslationUnit (VarDecl var (Bind a : (NamedType i32) = (Int 1))) (VarDecl var (Bind c : (NamedType i32) = (Int 3))) (VarDecl var (Bind e : (NamedType i32) = (Int 5))))");
        // Verify source ranges and PrePruneOrdinal still match the original TokenizedBuffer.
        const auto& FirstVarC = Output.tokens()[7];
        EXPECT_EQ(Output.raw(FirstVarC), "var");
        EXPECT_EQ(FirstVarC.Span.getBegin().getByteOffset(), Source.find("var c"));
        ASSERT_LT(FirstVarC.PrePruneOrdinal, Lexed.tokens().size());
        EXPECT_EQ(Lexed.tokens()[FirstVarC.PrePruneOrdinal].Span, FirstVarC.Span);
        EXPECT_GT(FirstVarC.PrePruneOrdinal, 7U);
        EXPECT_EQ(Output.tokens().back().Kind, TokenKind::EndOfFile);
        EXPECT_EQ(Output.tokens().back().PrePruneOrdinal, Lexed.tokens().back().PrePruneOrdinal);
    }

    // Condition expressions support logical operators, short-circuiting, unary plus/minus, ordered comparisons, membership, and builtin queries.
    TEST_F(PreprocessorTest, EvaluatesAllCondExprOperatorsAndShortCircuiting)
    {
        const auto Output = run("#if (feature.simd && target.hasFeature(\"avx2\") && !target.hasFeature(\"neon\") && target.arch == TargetArch.X86_64 && target.pointerWidth == 64 && target.byteOrder == ByteOrder.LittleEndian && build.mode == BuildMode.Debug && ink.version >= version(0, 2, 0) && ink.version < version(1, 0, 0) && ink.version.major == 0 && ink.version.minor == 2 && ink.version.patch == 1 && target.os !in [TargetOS.Linux, TargetOS.MacOS,] && config.level == +2 && +config.level == 2 && +-config.level == -2 && -config.level == -2 && config.tag == \"alpha\" && (!feature.legacy || unknown.symbol_short_circuited))\nconst OK: i32 = 1;\n#endif\n#if (feature.legacy && unknown.never_evaluated)\nconst BAD: i32 = 2;\n#endif\n");
        ASSERT_TRUE(Output.succeeded());
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        const auto Parsed = parser::parse(Context, Output);
        ASSERT_TRUE(Parsed.Succeeded);
        EXPECT_EQ(ast::dumpAst(*Parsed.Root), "(TranslationUnit (VarDecl const (Bind OK : (NamedType i32) = (Int 1))))");
    }

    // With an empty list, 'in' selects the #else branch and '!in' selects the #if branch.
    TEST_F(PreprocessorTest, EmptyListMembershipSelectsExpectedBranches)
    {
        const auto Output = run("#if (1 in [])\nInThen\n#else\nInElse\n#endif\n#if (1 !in [])\nNotInThen\n#else\nNotInElse\n#endif\n#if (1 in ([1]))\nGroupedIn\n#endif\n");
        ASSERT_TRUE(Output.succeeded());
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        const auto& Tokens = Output.tokens();
        ASSERT_EQ(Tokens.size(), 4U);
        EXPECT_EQ(Output.raw(Tokens[0]), "InElse");
        EXPECT_EQ(Output.raw(Tokens[1]), "NotInThen");
        EXPECT_EQ(Output.raw(Tokens[2]), "GroupedIn");
        EXPECT_TRUE(Tokens[3].is(TokenKind::EndOfFile));
    }

    // List construction enforces homogeneity and flat elements only when evaluated, while list equality allows empty lists and rejects mismatched non-empty element types.
    TEST_F(PreprocessorTest, EvaluatesListEqualityNestingAndShortCircuitIsolation)
    {
        const auto ShortCircuitNested = run("#if (true || ([([1])] == []))\nconst SC_OK: i32 = 1;\n#endif\n");
        ASSERT_TRUE(ShortCircuitNested.succeeded());
        EXPECT_TRUE(Diagnostics.diagnostics().empty());

        const auto NestedInBool = run("#if (true in [1 in [1]])\nconst BOOL_LIST_OK: i32 = 2;\n#endif\n");
        ASSERT_TRUE(NestedInBool.succeeded());
        EXPECT_TRUE(Diagnostics.diagnostics().empty());

        const auto ListEquality = run("#if ([] == [] && [1] != [] && [] != [1] && [1, 2] == [1, 2] && [1, 2] != [2, 1] && !([1] == []) && !([1, 2] == [2, 1]))\nconst LIST_EQ_OK: i32 = 3;\n#endif\n");
        ASSERT_TRUE(ListEquality.succeeded());
        EXPECT_TRUE(Diagnostics.diagnostics().empty());

        const auto ActiveNested = run("#if ([([1])] == [])\n#endif\n");
        EXPECT_FALSE(ActiveNested.succeeded());
        ASSERT_FALSE(Diagnostics.diagnostics().empty());
        EXPECT_EQ(Diagnostics.diagnostics()[0].Kind, DiagnosticKind::PreprocessorInvalidCondition);

        const auto ActiveHeterogeneous = run("#if ([1, \"a\"] == [])\n#endif\n");
        EXPECT_FALSE(ActiveHeterogeneous.succeeded());
        ASSERT_FALSE(Diagnostics.diagnostics().empty());
        EXPECT_EQ(Diagnostics.diagnostics()[0].Kind, DiagnosticKind::PreprocessorInvalidCondition);

        const auto MismatchedListEq = run("#if ([1] == [\"a\"])\n#endif\n");
        EXPECT_FALSE(MismatchedListEq.succeeded());
        ASSERT_FALSE(Diagnostics.diagnostics().empty());
        EXPECT_EQ(Diagnostics.diagnostics()[0].Kind, DiagnosticKind::PreprocessorInvalidCondition);

        const auto MismatchedEnumListEq = run("#if ([TargetOS.Windows] != [BuildMode.Debug])\n#endif\n");
        EXPECT_FALSE(MismatchedEnumListEq.succeeded());
        ASSERT_FALSE(Diagnostics.diagnostics().empty());
        EXPECT_EQ(Diagnostics.diagnostics()[0].Kind, DiagnosticKind::PreprocessorInvalidCondition);
    }

    // Membership 'in' and '!in' validate the left-hand side before evaluating the right-hand side.
    TEST_F(PreprocessorTest, MembershipValidatesLeftOperandBeforeRightOperand)
    {
        const auto ListOnLeft = run("#if ([1] in unknown.never_resolved)\n#endif\n");
        EXPECT_FALSE(ListOnLeft.succeeded());
        ASSERT_EQ(Diagnostics.diagnostics().size(), 1U);
        EXPECT_EQ(Diagnostics.diagnostics()[0].Kind, DiagnosticKind::PreprocessorInvalidCondition);
        EXPECT_NE(core::DiagnosticFormatter{}.format(Diagnostics.diagnostics()[0]).Message.find("must not be a list"), std::string::npos);

        const auto ListOnLeftEmptyRight = run("#if ([1] in [])\n#endif\n");
        EXPECT_FALSE(ListOnLeftEmptyRight.succeeded());
        ASSERT_EQ(Diagnostics.diagnostics().size(), 1U);
        EXPECT_EQ(Diagnostics.diagnostics()[0].Kind, DiagnosticKind::PreprocessorInvalidCondition);
        EXPECT_NE(core::DiagnosticFormatter{}.format(Diagnostics.diagnostics()[0]).Message.find("must not be a list"), std::string::npos);

        const auto UnknownOnLeftEmptyRight = run("#if (unknown.symbol in [])\n#endif\n");
        EXPECT_FALSE(UnknownOnLeftEmptyRight.succeeded());
        ASSERT_EQ(Diagnostics.diagnostics().size(), 1U);
        EXPECT_EQ(Diagnostics.diagnostics()[0].Kind, DiagnosticKind::PreprocessorInvalidCondition);
        EXPECT_NE(core::DiagnosticFormatter{}.format(Diagnostics.diagnostics()[0]).Message.find("unknown preprocessor environment symbol"), std::string::npos);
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

    // Pruning tokens between two '&' tokens never merges them into '&&', keeping original token identities intact.
    TEST_F(PreprocessorTest, PruningDoesNotMergeAdjacentTokens)
    {
        const auto Output = run("var x = &#if (false)\np\n#endif\n&p;");
        ASSERT_TRUE(Output.succeeded());
        std::size_t AmpCount = 0;
        for (const auto& Entry : Output.tokens())
        {
            if (Entry.is(TokenKind::Amp))
            {
                ++AmpCount;
            }
            EXPECT_NE(Entry.Kind, TokenKind::AmpAmp);
        }
        EXPECT_EQ(AmpCount, 2U);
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

    // Condition type checks reject non-bool roots, chained comparisons, separated '! in', unary plus on non-int, and mismatched operand types.
    TEST_F(PreprocessorTest, ReportsConditionTypeAndSyntaxErrors)
    {
        {
            const auto Output = run("#if (config.level)\n#endif\n");
            EXPECT_FALSE(Output.succeeded());
            ASSERT_FALSE(Diagnostics.diagnostics().empty());
            EXPECT_EQ(Diagnostics.diagnostics()[0].Kind, DiagnosticKind::PreprocessorInvalidCondition);
        }
        {
            const auto Output = run("#if (+true == 1)\n#endif\n");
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
            const auto Output = run("#if (1 !in [])\nconst OK: i32 = 1;\n#endif\n");
            EXPECT_TRUE(Output.succeeded());
            EXPECT_TRUE(Diagnostics.diagnostics().empty());
        }
        {
            const auto Output = run("#if (1 ! in [])\n#endif\n");
            EXPECT_FALSE(Output.succeeded());
            ASSERT_FALSE(Diagnostics.diagnostics().empty());
            EXPECT_EQ(Diagnostics.diagnostics()[0].Kind, DiagnosticKind::PreprocessorExpectedToken);
        }
        {
            const auto Output = run("#if (target.os ! in [TargetOS.Windows])\n#endif\n");
            EXPECT_FALSE(Output.succeeded());
            ASSERT_FALSE(Diagnostics.diagnostics().empty());
            EXPECT_EQ(Diagnostics.diagnostics()[0].Kind, DiagnosticKind::PreprocessorExpectedToken);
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

    // Negative 64-bit signed minimum literal parses cleanly only when '-' applies directly to the literal, rejecting '+/-' combinations and overflow.
    TEST_F(PreprocessorTest, HandlesSignedInt64BoundaryInConditions)
    {
        const auto Valid = run("#if (-9223372036854775808 < 0 && -0x8000000000000000 == -9223372036854775808)\nconst MIN_OK: i32 = 1;\n#endif\n");
        ASSERT_TRUE(Valid.succeeded());
        EXPECT_TRUE(Diagnostics.diagnostics().empty());

        const auto Overflow = run("#if (9223372036854775808 == 0)\n#endif\n");
        EXPECT_FALSE(Overflow.succeeded());
        ASSERT_FALSE(Diagnostics.diagnostics().empty());
        EXPECT_EQ(Diagnostics.diagnostics()[0].Kind, DiagnosticKind::PreprocessorInvalidCondition);

        const auto ParenthesizedOverflow = run("#if (-(9223372036854775808) == 0)\n#endif\n");
        EXPECT_FALSE(ParenthesizedOverflow.succeeded());
        ASSERT_FALSE(Diagnostics.diagnostics().empty());
        EXPECT_EQ(Diagnostics.diagnostics()[0].Kind, DiagnosticKind::PreprocessorInvalidCondition);

        const auto PlusMinOverflow = run("#if (-+9223372036854775808 == 0)\n#endif\n");
        EXPECT_FALSE(PlusMinOverflow.succeeded());
        ASSERT_FALSE(Diagnostics.diagnostics().empty());
        EXPECT_EQ(Diagnostics.diagnostics()[0].Kind, DiagnosticKind::PreprocessorInvalidCondition);

        const auto NegationOverflow = run("#if (-(-9223372036854775808) == 0)\n#endif\n");
        EXPECT_FALSE(NegationOverflow.succeeded());
        ASSERT_FALSE(Diagnostics.diagnostics().empty());
        EXPECT_EQ(Diagnostics.diagnostics()[0].Kind, DiagnosticKind::PreprocessorInvalidCondition);
    }

    // Standard environment construction injects canonical TargetContext enums, TargetBackend, RISC-V architectures, version components, and build modes.
    TEST_F(PreprocessorTest, StandardEnvironmentPopulatesTargetContextAndVersionSymbols)
    {
        const target::TargetContext RiscV64Target(target::PointerWidth::Bits64, target::ByteOrder::LittleEndian, target::TargetArch::RiscV64, target::TargetOS::Linux);
        const auto RiscVEnv = PreprocessorEnvironment::createStandard(RiscV64Target, BuildMode::Release, core::Version(1, 3, 5));
        ASSERT_TRUE(RiscVEnv.has_value());
        const auto RiscVOut = runWith("#if (target.os == TargetOS.Linux && target.arch == TargetArch.RiscV64 && target.backend == TargetBackend.AOT && target.pointerWidth == 64 && target.byteOrder == ByteOrder.LittleEndian && build.mode == BuildMode.Release && !target.hasFeature(\"avx2\") && ink.version == version(1, 3, 5) && ink.version.major == 1 && ink.version.minor == 3 && ink.version.patch == 5)\nconst RISCV_OK: i32 = 1;\n#endif\n", *RiscVEnv);
        ASSERT_TRUE(RiscVOut.succeeded());
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        const auto RiscVParsed = parser::parse(Context, RiscVOut);
        ASSERT_TRUE(RiscVParsed.Succeeded);
        EXPECT_EQ(ast::dumpAst(*RiscVParsed.Root), "(TranslationUnit (VarDecl const (Bind RISCV_OK : (NamedType i32) = (Int 1))))");

        const target::TargetContext MacArmTarget(target::PointerWidth::Bits64, target::ByteOrder::LittleEndian, target::TargetArch::AArch64, target::TargetOS::MacOS);
        const auto MacArmEnv = PreprocessorEnvironment::createStandard(MacArmTarget);
        ASSERT_TRUE(MacArmEnv.has_value());
        const auto MacArmOut = runWith("#if (target.os == TargetOS.MacOS && target.arch == TargetArch.AArch64 && target.backend == TargetBackend.AOT && target.os !in [TargetOS.Windows, TargetOS.Linux, TargetOS.Unknown, TargetOS.None] && target.arch !in [TargetArch.X86, TargetArch.X86_64, TargetArch.Unknown, TargetArch.RiscV32, TargetArch.RiscV64] && build.mode == BuildMode.Debug)\nconst MAC_ARM_OK: i32 = 2;\n#endif\n", *MacArmEnv);
        ASSERT_TRUE(MacArmOut.succeeded());
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        const auto MacArmParsed = parser::parse(Context, MacArmOut);
        ASSERT_TRUE(MacArmParsed.Succeeded);
        EXPECT_EQ(ast::dumpAst(*MacArmParsed.Root), "(TranslationUnit (VarDecl const (Bind MAC_ARM_OK : (NamedType i32) = (Int 2))))");

        const PreprocessorStandardOptions DefaultOptions;
        EXPECT_EQ(DefaultOptions.Target, target::TargetContext::native());
        EXPECT_EQ(DefaultOptions.Target.backend(), target::TargetBackend::AOT);
    }

    // External feature and config keys undergo Unicode NFC normalization and lexical identifier validation, rejecting invalid or conflicting keys without partial injection.
    TEST_F(PreprocessorTest, ValidatesAndNormalizesExternalFeatureAndConfigKeys)
    {
        EXPECT_EQ(normalizePreprocessorKey(utf8(u8"e\u0301"), false).value_or(""), utf8(u8"\u00E9"));
        EXPECT_EQ(normalizePreprocessorKey("assoc", false).value_or(""), "assoc");
        EXPECT_EQ(normalizePreprocessorKey("match", false).value_or(""), "match");
        EXPECT_EQ(normalizePreprocessorKey("ref", false).value_or(""), "ref");
        EXPECT_EQ(normalizePreprocessorKey("unsafe", false).value_or(""), "unsafe");
        EXPECT_EQ(normalizePreprocessorKey("render.backend", true).value_or(""), "render.backend");
        EXPECT_EQ(normalizePreprocessorKey(utf8(u8"r.e\u0301"), true).value_or(""), utf8(u8"r.\u00E9"));

        for (const std::string_view BadFeature : {"", "_", "class", "async", "await", "elif", "switch", "default", "a.b", "1abc", "a-b"})
        {
            const auto Res = normalizePreprocessorKey(BadFeature, false);
            EXPECT_FALSE(Res.has_value()) << BadFeature;
        }
        for (const std::string_view BadConfig : {"", "_", "render..backend", ".render", "render.", "render.class", "render._", "render.async"})
        {
            const auto Res = normalizePreprocessorKey(BadConfig, true);
            EXPECT_FALSE(Res.has_value()) << BadConfig;
        }

        // Canonical duplicates with identical values merge cleanly and yield identical digests.
        PreprocessorStandardOptions OptsA;
        OptsA.Target = target::TargetContext(target::PointerWidth::Bits64, target::ByteOrder::LittleEndian, target::TargetArch::X86_64, target::TargetOS::Linux);
        OptsA.FeatureEntries = {{utf8(u8"e\u0301"), true}, {utf8(u8"\u00E9"), true}};
        OptsA.ConfigEntries = {{utf8(u8"cfg.e\u0301"), PreprocessorConfigValue(std::int64_t{7})}, {utf8(u8"cfg.\u00E9"), PreprocessorConfigValue(std::int64_t{7})}};
        const auto EnvA = PreprocessorEnvironment::createStandard(OptsA);
        ASSERT_TRUE(EnvA.has_value());

        PreprocessorStandardOptions OptsB;
        OptsB.Target = OptsA.Target;
        OptsB.FeatureEntries = {{utf8(u8"\u00E9"), true}};
        OptsB.ConfigEntries = {{utf8(u8"cfg.\u00E9"), PreprocessorConfigValue(std::int64_t{7})}};
        const auto EnvB = PreprocessorEnvironment::createStandard(OptsB);
        ASSERT_TRUE(EnvB.has_value());
        EXPECT_EQ(EnvA->computeDigest(), EnvB->computeDigest());

        const auto UnicodeOut = runWith(utf8(u8"#if (feature.\u00E9 && config.cfg.\u00E9 == 7)\nconst OK: i32 = 1;\n#endif\n"), *EnvA);
        ASSERT_TRUE(UnicodeOut.succeeded());
        EXPECT_TRUE(Diagnostics.diagnostics().empty());

        // Canonical conflicts in the same layer fail and never partially inject.
        PreprocessorStandardOptions ConflictOpts;
        ConflictOpts.FeatureEntries = {{"valid_first", true}, {utf8(u8"e\u0301"), true}, {utf8(u8"\u00E9"), false}};
        const auto ConflictEnv = PreprocessorEnvironment::createStandard(ConflictOpts);
        ASSERT_FALSE(ConflictEnv.has_value());
        EXPECT_EQ(ConflictEnv.error().Kind, PreprocessorKeyErrorKind::ConflictingDuplicate);

        PreprocessorEnvironment DirectEnv;
        const std::vector<std::pair<std::string, bool>> BadBatch = {{"good_key", true}, {"class", false}};
        const auto BatchRes = DirectEnv.defineFeatures(BadBatch);
        EXPECT_FALSE(BatchRes.has_value());
        EXPECT_EQ(DirectEnv.findValue("feature.good_key"), nullptr);

        const std::vector<std::pair<std::string, PreprocessorConfigValue>> ConflictConfigBatch = {
            {"good.cfg", PreprocessorConfigValue(std::int64_t{1})},
            {utf8(u8"dup.e\u0301"), PreprocessorConfigValue(std::int64_t{1})},
            {utf8(u8"dup.\u00E9"), PreprocessorConfigValue(true)},
        };
        const auto ConfigBatchRes = DirectEnv.defineConfigs(ConflictConfigBatch);
        EXPECT_FALSE(ConfigBatchRes.has_value());
        EXPECT_EQ(ConfigBatchRes.error().Kind, PreprocessorKeyErrorKind::ConflictingDuplicate);
        EXPECT_EQ(DirectEnv.findValue("config.good.cfg"), nullptr);
    }

    // Environment digests are deterministic across feature ordering, distinguish HasTargetFeatureQuery, and become nullopt once a custom function is registered.
    TEST_F(PreprocessorTest, ComputesDeterministicDigestsAndInvalidatesOnOpaqueFunctions)
    {
        PreprocessorEnvironment BareA;
        PreprocessorEnvironment BareB;
        const auto BareDigestA = BareA.computeDigest();
        ASSERT_TRUE(BareDigestA.has_value());
        EXPECT_EQ(BareDigestA, BareB.computeDigest());
        EXPECT_FALSE(BareA.hasTargetFeatureQuery());

        const target::TargetContext LinuxX64(target::PointerWidth::Bits64, target::ByteOrder::LittleEndian, target::TargetArch::X86_64, target::TargetOS::Linux);
        PreprocessorEnvironment WithEmptyTargetFeatures;
        WithEmptyTargetFeatures.defineTarget(LinuxX64, {});
        EXPECT_TRUE(WithEmptyTargetFeatures.hasTargetFeatureQuery());
        const auto EmptyFeaturesDigest = WithEmptyTargetFeatures.computeDigest();
        ASSERT_TRUE(EmptyFeaturesDigest.has_value());
        EXPECT_NE(EmptyFeaturesDigest, BareDigestA);

        // Unordered duplicate target features normalize to identical digests.
        PreprocessorStandardOptions Opts1;
        Opts1.Target = LinuxX64;
        Opts1.TargetFeatures = {"sse4", "avx2", "avx2"};
        PreprocessorStandardOptions Opts2;
        Opts2.Target = LinuxX64;
        Opts2.TargetFeatures = {"avx2", "sse4"};
        const auto Env1 = PreprocessorEnvironment::createStandard(Opts1);
        const auto Env2 = PreprocessorEnvironment::createStandard(Opts2);
        ASSERT_TRUE(Env1.has_value());
        ASSERT_TRUE(Env2.has_value());
        EXPECT_EQ(Env1->computeDigest(), Env2->computeDigest());
        EXPECT_EQ(std::vector<std::string>(Env1->targetFeatures().begin(), Env1->targetFeatures().end()), (std::vector<std::string>{"avx2", "sse4"}));

        // Changing target features changes digest.
        Opts2.TargetFeatures = {"avx2"};
        const auto Env3 = PreprocessorEnvironment::createStandard(Opts2);
        ASSERT_TRUE(Env3.has_value());
        EXPECT_NE(Env1->computeDigest(), Env3->computeDigest());

        // Public defineFunction permanently marks the environment opaque even after defineTarget is called again.
        PreprocessorEnvironment CustomEnv = *Env1;
        EXPECT_FALSE(CustomEnv.hasOpaqueCustomFunction());
        ASSERT_TRUE(CustomEnv.computeDigest().has_value());
        CustomEnv.defineFunction("custom.probe", [](std::span<const PreprocessorValue>) -> PreprocessorCallResult
                                 {
                                     return {PreprocessorValue(true), {}};
                                 });
        EXPECT_TRUE(CustomEnv.hasOpaqueCustomFunction());
        EXPECT_FALSE(CustomEnv.computeDigest().has_value());
        const std::vector<std::string> ReappliedFeatures = {"avx2", "sse4"};
        CustomEnv.defineTarget(LinuxX64, ReappliedFeatures);
        EXPECT_TRUE(CustomEnv.hasOpaqueCustomFunction());
        EXPECT_FALSE(CustomEnv.computeDigest().has_value());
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

    // Preprocessor nesting limits are isolated per FrontendContext request without mutating process-global state.
    TEST_F(PreprocessorTest, ObservesPerRequestFrontendContextNestingLimits)
    {
        const auto RunWithLimit = [&](std::uint32_t MaxDepth, std::string Source, core::CollectingDiagnosticConsumer& OutDiags)
        {
            core::SourceManager LocalSources;
            core::DiagnosticEngine LocalEngine;
            LocalEngine.addConsumer(OutDiags);
            core::FrontendConfigLimits Limits = core::defaultFrontendConfigLimits();
            Limits.PreprocessorMaxNestingDepth = MaxDepth;
            FrontendContext LocalContext(LocalSources, LocalEngine, Limits);
            const auto Lexed = tokenizer::tokenize(LocalContext, std::move(Source));
            EXPECT_TRUE(Lexed.succeeded());
            return preprocess(LocalContext, Lexed, Env);
        };

        {
            core::CollectingDiagnosticConsumer LocalDiags;
            const auto DeepConditional = RunWithLimit(2U, "#if (true)\n#if (true)\n#if (true)\nconst X: i32 = 1;\n#endif\n#endif\n#endif\n", LocalDiags);
            EXPECT_FALSE(DeepConditional.succeeded());
            ASSERT_FALSE(LocalDiags.diagnostics().empty());
            EXPECT_EQ(LocalDiags.diagnostics()[0].Kind, DiagnosticKind::PreprocessorInvalidCondition);
        }
        {
            core::CollectingDiagnosticConsumer LocalDiags;
            const auto DeepNotChain = RunWithLimit(4U, "#if (!!!!true)\nconst X: i32 = 1;\n#endif\n", LocalDiags);
            EXPECT_FALSE(DeepNotChain.succeeded());
            ASSERT_FALSE(LocalDiags.diagnostics().empty());
            EXPECT_EQ(LocalDiags.diagnostics()[0].Kind, DiagnosticKind::PreprocessorInvalidCondition);
        }
        {
            core::CollectingDiagnosticConsumer LocalDiags;
            const auto DeepNegChain = RunWithLimit(4U, "#if (----1 == 1)\nconst X: i32 = 1;\n#endif\n", LocalDiags);
            EXPECT_FALSE(DeepNegChain.succeeded());
            ASSERT_FALSE(LocalDiags.diagnostics().empty());
            EXPECT_EQ(LocalDiags.diagnostics()[0].Kind, DiagnosticKind::PreprocessorInvalidCondition);
        }
        {
            core::CollectingDiagnosticConsumer LocalDiags;
            const auto AllowedConditional = RunWithLimit(8U, "#if (true)\n#if (true)\n#if (true)\nconst X: i32 = 1;\n#endif\n#endif\n#endif\n", LocalDiags);
            EXPECT_TRUE(AllowedConditional.succeeded());
            EXPECT_TRUE(LocalDiags.diagnostics().empty());
        }
        {
            core::CollectingDiagnosticConsumer LocalDiags;
            const auto AllowedUnaryChain = RunWithLimit(8U, "#if (!!!!true && +++1 == 1 && ---1 == -1)\nconst X: i32 = 1;\n#endif\n", LocalDiags);
            EXPECT_TRUE(AllowedUnaryChain.succeeded());
            EXPECT_TRUE(LocalDiags.diagnostics().empty());
        }
    }

    // Concurrent frontend requests with distinct FrontendContext limits execute independently and match serial results.
    TEST_F(PreprocessorTest, ConcurrentRequestsIsolateFrontendLimitsAndDiagnostics)
    {
        const std::string NestedSource = "#if (true)\n#if (true)\n#if (true)\nconst V: i32 = ((((1))));\n#endif\n#endif\n#endif\n";
        std::atomic<bool> Start{false};
        std::atomic<bool> TightFailed{false};
        std::atomic<bool> GenerousSucceeded{false};
        std::atomic<bool> ParserTightFailed{false};

        std::thread TightPreproc([&]()
                                 {
                                     while (!Start.load(std::memory_order_acquire))
                                     {
                                         std::this_thread::yield();
                                     }
                                     for (int Iter = 0; Iter < 32; ++Iter)
                                     {
                                         core::SourceManager LocalSources;
                                         core::DiagnosticEngine LocalEngine;
                                         core::CollectingDiagnosticConsumer LocalDiags;
                                         LocalEngine.addConsumer(LocalDiags);
                                         core::FrontendConfigLimits Limits{2U, 64U};
                                         FrontendContext LocalContext(LocalSources, LocalEngine, Limits);
                                         const auto Lexed = tokenizer::tokenize(LocalContext, NestedSource);
                                         const auto Out = preprocess(LocalContext, Lexed, Env);
                                         if (!Out.succeeded() && !LocalDiags.diagnostics().empty() && LocalDiags.diagnostics()[0].Kind == DiagnosticKind::PreprocessorInvalidCondition)
                                         {
                                             TightFailed.store(true, std::memory_order_relaxed);
                                         }
                                         else
                                         {
                                             TightFailed.store(false, std::memory_order_relaxed);
                                             return;
                                         }
                                     }
                                 });

        std::thread GenerousBoth([&]()
                                 {
                                     while (!Start.load(std::memory_order_acquire))
                                     {
                                         std::this_thread::yield();
                                     }
                                     for (int Iter = 0; Iter < 32; ++Iter)
                                     {
                                         core::SourceManager LocalSources;
                                         core::DiagnosticEngine LocalEngine;
                                         core::CollectingDiagnosticConsumer LocalDiags;
                                         LocalEngine.addConsumer(LocalDiags);
                                         core::FrontendConfigLimits Limits{16U, 64U};
                                         FrontendContext LocalContext(LocalSources, LocalEngine, Limits);
                                         const auto Lexed = tokenizer::tokenize(LocalContext, NestedSource);
                                         const auto Out = preprocess(LocalContext, Lexed, Env);
                                         const auto Parsed = parser::parse(LocalContext, Out);
                                         if (Out.succeeded() && Parsed.Succeeded && LocalDiags.diagnostics().empty())
                                         {
                                             GenerousSucceeded.store(true, std::memory_order_relaxed);
                                         }
                                         else
                                         {
                                             GenerousSucceeded.store(false, std::memory_order_relaxed);
                                             return;
                                         }
                                     }
                                 });

        std::thread TightParser([&]()
                                {
                                    while (!Start.load(std::memory_order_acquire))
                                    {
                                        std::this_thread::yield();
                                    }
                                    for (int Iter = 0; Iter < 32; ++Iter)
                                    {
                                        core::SourceManager LocalSources;
                                        core::DiagnosticEngine LocalEngine;
                                        core::CollectingDiagnosticConsumer LocalDiags;
                                        LocalEngine.addConsumer(LocalDiags);
                                        core::FrontendConfigLimits Limits{16U, 4U};
                                        FrontendContext LocalContext(LocalSources, LocalEngine, Limits);
                                        const auto Lexed = tokenizer::tokenize(LocalContext, NestedSource);
                                        const auto Out = preprocess(LocalContext, Lexed, Env);
                                        const auto Parsed = parser::parse(LocalContext, Out);
                                        if (Out.succeeded() && !Parsed.Succeeded && !LocalDiags.diagnostics().empty() && LocalDiags.diagnostics()[0].Kind == DiagnosticKind::ParserNestingLimitExceeded)
                                        {
                                            ParserTightFailed.store(true, std::memory_order_relaxed);
                                        }
                                        else
                                        {
                                            ParserTightFailed.store(false, std::memory_order_relaxed);
                                            return;
                                        }
                                    }
                                });

        Start.store(true, std::memory_order_release);
        TightPreproc.join();
        GenerousBoth.join();
        TightParser.join();

        EXPECT_TRUE(TightFailed.load());
        EXPECT_TRUE(GenerousSucceeded.load());
        EXPECT_TRUE(ParserTightFailed.load());
    }
} // namespace ink::frontend::preprocessor::test
