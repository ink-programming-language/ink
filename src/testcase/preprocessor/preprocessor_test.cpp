#include "../frontend_test_support.h"
#include "ink/core/config/request_config.h"
#include "ink/core/diagnostic/diagnostic_formatter.h"
#include "ink/frontend/parser/parser.h"
#include "ink/frontend/preprocessor/preprocessor.h"

#include <array>
#include <barrier>
#include <concepts>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace ink::frontend::preprocessor::test
{
    using core::DiagnosticKind;
    using core::DiagnosticRelatedKind;
    using frontend::test::utf8;
    using tokenizer::TokenKind;

    namespace
    {
        target::TargetContext makeTarget(std::vector<std::string> EnabledFeatures, target::TargetOS OS = target::TargetOS::Linux)
        {
            target::TargetContextMetadata Metadata;
            Metadata.EnabledFeatures = std::move(EnabledFeatures);
            auto Target = target::TargetContext::tryCreate(target::TargetArch::X86_64, OS, target::ByteOrder::LittleEndian, true, std::move(Metadata));
            if (!Target)
            {
                INK_PANIC("invalid X86_64 test target");
            }
            return std::move(*Target);
        }
    } // namespace

    class PreprocessorTest : public frontend::test::FrontendTestFixture
    {
        protected:
            PreprocessorTest()
            {
                PreprocessorStandardOptions Options;
                Options.Target = makeTarget({"avx2", "sse4"}, target::TargetOS::Windows);
                Options.InkVersion = core::Version(0, 2, 1);
                Options.FeatureEntries = {{"simd", true}, {"legacy", false}};
                Options.ConfigEntries = {
                    {"level", PreprocessorConfigValue(std::int64_t{2})},
                    {"tag", PreprocessorConfigValue("alpha")},
                };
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
                const auto Lexed = frontend::test::tokenizeMemory(Context, std::move(Source));
                EXPECT_TRUE(Lexed.succeeded());
                return preprocess(Context, Lexed, Environment);
            }

            PreprocessedBuffer runWithLimit(std::uint32_t Depth, std::string Source)
            {
                core::FrontendConfigLimits Limits;
                Limits.PreprocessorMaxNestingDepth = Depth;
                FrontendContext LimitedContext(Sources, DiagnosticEngine, Limits);
                Diagnostics.clear();
                const auto Lexed = frontend::test::tokenizeMemory(LimitedContext, std::move(Source));
                EXPECT_TRUE(Lexed.succeeded());
                return preprocess(LimitedContext, Lexed, Env);
            }

            void expectConstant(const PreprocessedBuffer& Buffer, std::string_view Name)
            {
                ASSERT_TRUE(Buffer.succeeded());
                const auto& Tokens = Buffer.tokens();
                ASSERT_GE(Tokens.size(), 3U);
                const std::size_t Assign = Tokens[2].is(TokenKind::Colon) ? 4U : 2U;
                ASSERT_EQ(Tokens.size(), Assign + 4U);
                EXPECT_EQ(Tokens[0].Kind, TokenKind::KwConst);
                EXPECT_EQ(Buffer.raw(Tokens[1]), Name);
                EXPECT_EQ(Tokens[Assign].Kind, TokenKind::Assign);
                EXPECT_EQ(Tokens[Assign + 1U].Kind, TokenKind::IntegerLiteral);
                EXPECT_EQ(Tokens[Assign + 2U].Kind, TokenKind::Semicolon);
                EXPECT_EQ(Tokens.back().Kind, TokenKind::EndOfFile);
                EXPECT_TRUE(Diagnostics.diagnostics().empty());
            }

            PreprocessedBuffer expectError(std::string Source, DiagnosticKind ExpectedKind, std::string_view MessageSubstr = {})
            {
                SCOPED_TRACE(Source);
                auto Out = run(std::move(Source));
                EXPECT_FALSE(Out.succeeded());
                EXPECT_FALSE(Diagnostics.diagnostics().empty());
                if (!Diagnostics.diagnostics().empty())
                {
                    ::ink::test::expectDiagnostic(Diagnostics.diagnostics().front(), ExpectedKind);
                    if (!MessageSubstr.empty())
                    {
                        EXPECT_NE(core::formatDiagnosticMessage(Diagnostics.diagnostics().front()).Message.find(MessageSubstr), std::string::npos);
                    }
                }
                return Out;
            }

            PreprocessorEnvironment Env;
    };

    // Active #if, #elif, and #else chains emit only the first matching branch while preserving original token spans and PrePruneOrdinals.
    TEST_F(PreprocessorTest, EvaluatesIfElifElseAndPreservesSourceRangesAndOrdinals)
    {
        const std::string Source = "var a: i32 = 1;\n#if (target.os == TargetOS.Linux)\nvar b: i32 = 2;\n#elif (target.os == TargetOS.Windows)\nvar c: i32 = 3;\n#else\nvar d: i32 = 4;\n#endif\nvar e: i32 = 5;\n";
        const auto Lexed = frontend::test::tokenizeMemory(Context, Source);
        ASSERT_TRUE(Lexed.succeeded());
        const auto Output = preprocess(Context, Lexed, Env);
        ASSERT_TRUE(Output.succeeded());
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        ASSERT_EQ(Output.tokens().size(), 22U);
        EXPECT_EQ(Output.raw(Output.tokens()[1]), "a");
        EXPECT_EQ(Output.raw(Output.tokens()[8]), "c");
        EXPECT_EQ(Output.raw(Output.tokens()[15]), "e");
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
        expectConstant(Output, "OK");
    }

    // Strict and inclusive comparisons differ at equality, including the largest version component and signed integers.
    TEST_F(PreprocessorTest, OrdersIntegersAndVersionsAcrossEqualityBoundaries)
    {
        struct Case
        {
                const char* Expression;
                bool Expected;
        };
        constexpr Case Cases[] = {
            {"-9223372036854775808 < 9223372036854775807", true},
            {"2 < 2", false},
            {"3 < 2", false},
            {"-1 <= 0", true},
            {"2 <= 2", true},
            {"3 <= 2", false},
            {"1 > 2", false},
            {"2 > 2", false},
            {"9223372036854775807 > -9223372036854775808", true},
            {"1 >= 2", false},
            {"2 >= 2", true},
            {"3 >= 2", true},
            {"version(0, 4294967295, 4294967295) < version(1, 0, 0)", true},
            {"ink.version < version(0, 2, 1)", false},
            {"ink.version <= version(0, 2, 1)", true},
            {"ink.version <= version(0, 1, 4294967295)", false},
            {"ink.version > version(0, 2, 0)", true},
            {"ink.version > version(0, 2, 1)", false},
            {"ink.version >= version(0, 2, 1)", true},
            {"ink.version >= version(4294967295, 0, 0)", false},
        };
        for (const auto& Entry : Cases)
        {
            SCOPED_TRACE(Entry.Expression);
            const auto Output = run(std::string("#if (") + Entry.Expression + ") const Yes = 1; #else const No = 0; #endif");
            expectConstant(Output, Entry.Expected ? "Yes" : "No");
        }
    }

    // Only evaluated operands require bool. Invalid left operands suppress calls on the right and diagnose the operator.
    TEST_F(PreprocessorTest, ChecksLogicalOperandsAtTheEvaluatedOperator)
    {
        std::size_t Calls = 0;
        const auto Probe = [&](std::span<const PreprocessorValue>) -> PreprocessorCallResult
        {
            ++Calls;
            return {PreprocessorValue(true), {}};
        };
        ASSERT_TRUE(Env.defineFunction("probe", Probe));
        struct Case
        {
                const char* Expression;
                std::string_view Operator;
        };
        constexpr Case Cases[] = {
            {"!1", "!"},
            {"1 && true", "&&"},
            {"1 && probe()", "&&"},
            {"1 || probe()", "||"},
            {"true && 1", "&&"},
            {"false || 1", "||"},
        };
        for (const auto& Entry : Cases)
        {
            SCOPED_TRACE(Entry.Expression);
            const std::string Source = std::string("#if (") + Entry.Expression + ") bad #endif";
            const auto Output = expectError(Source, DiagnosticKind::PreprocessorInvalidCondition, "'bool'");
            ASSERT_EQ(Diagnostics.diagnostics().size(), 1U);
            EXPECT_EQ(core::sourceTextInRange(Source, Diagnostics.diagnostics().front().Span), Entry.Operator);
            ASSERT_EQ(Output.tokens().size(), 1U);
            EXPECT_TRUE(Output.tokens().front().is(TokenKind::EndOfFile));
        }
        expectConstant(run("#if (false && 1 || true || !1 && probe()) const OK = 1; #endif"), "OK");
        EXPECT_EQ(Calls, 0U);
        expectConstant(run("#if (false || true && probe()) const OK = 1; #endif"), "OK");
        EXPECT_EQ(Calls, 1U);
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
        expectConstant(ShortCircuitNested, "SC_OK");

        const auto NestedInBool = run("#if (true in [1 in [1]])\nconst BOOL_LIST_OK: i32 = 2;\n#endif\n");
        expectConstant(NestedInBool, "BOOL_LIST_OK");

        const auto ListEquality = run("#if ([] == [] && [1] != [] && [] != [1] && [1, 2] == [1, 2] && [1, 2] != [2, 1] && !([1] == []) && !([1, 2] == [2, 1]))\nconst LIST_EQ_OK: i32 = 3;\n#endif\n");
        expectConstant(ListEquality, "LIST_EQ_OK");

        expectError("#if ([([1])] == [])\n#endif\n", DiagnosticKind::PreprocessorInvalidCondition);
        expectError("#if ([1, \"a\"] == [])\n#endif\n", DiagnosticKind::PreprocessorInvalidCondition);
        expectError("#if ([1] == [\"a\"])\n#endif\n", DiagnosticKind::PreprocessorInvalidCondition);
        expectError("#if ([TargetOS.Windows] != [BuildMode.Debug])\n#endif\n", DiagnosticKind::PreprocessorInvalidCondition);
    }

    // Membership 'in' and '!in' validate the left-hand side before evaluating the right-hand side.
    TEST_F(PreprocessorTest, MembershipValidatesLeftOperandBeforeRightOperand)
    {
        expectError("#if ([1] in unknown.never_resolved)\n#endif\n", DiagnosticKind::PreprocessorInvalidCondition, "must not be a list");
        EXPECT_EQ(Diagnostics.diagnostics().size(), 1U);

        expectError("#if ([1] in [])\n#endif\n", DiagnosticKind::PreprocessorInvalidCondition, "must not be a list");
        EXPECT_EQ(Diagnostics.diagnostics().size(), 1U);

        expectError("#if (unknown.symbol in [])\n#endif\n", DiagnosticKind::PreprocessorInvalidCondition, "unknown preprocessor environment symbol");
        EXPECT_EQ(Diagnostics.diagnostics().size(), 1U);
    }

    // Nested conditionals inside inactive branches skip semantic evaluation while still enforcing directive pairing and condition syntax.
    TEST_F(PreprocessorTest, InactiveNestedBranchesSkipSemanticEvaluation)
    {
        const auto Output = run("#if (false)\n#if (nonexistent.flag && nonexistent.fn(1, 2))\nconst SKIP1: i32 = 1;\n#elif (another.missing == 3)\nconst SKIP2: i32 = 2;\n#else\nconst SKIP3: i32 = 3;\n#endif\n#else\nconst KEPT: i32 = 4;\n#endif\n");
        expectConstant(Output, "KEPT");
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
            ::ink::test::expectDiagnostic(Diagnostics.diagnostics()[0], DiagnosticKind::PreprocessorUnexpectedDirective);
        }
        {
            const auto Output = run("#if (true)\n#else\n#elif (false)\n#endif\n");
            EXPECT_FALSE(Output.succeeded());
            ASSERT_FALSE(Diagnostics.diagnostics().empty());
            ::ink::test::expectDiagnostic(Diagnostics.diagnostics()[0], DiagnosticKind::PreprocessorUnexpectedDirective);
        }
        {
            const auto Output = run("#if (true)\nvar x: i32 = 1;\n");
            EXPECT_FALSE(Output.succeeded());
            ASSERT_EQ(Diagnostics.diagnostics().size(), 1U);
            ::ink::test::expectDiagnostic(Diagnostics.diagnostics()[0], DiagnosticKind::PreprocessorUnterminatedConditional);
            ASSERT_EQ(Diagnostics.diagnostics()[0].Related.size(), 1U);
            EXPECT_EQ(Diagnostics.diagnostics()[0].Related[0].Kind, DiagnosticRelatedKind::UnclosedPreprocessorDirective);
        }
    }

    // Condition type checks reject non-bool roots, chained comparisons, separated '! in', unary plus on non-int, and mismatched operand types.
    TEST_F(PreprocessorTest, ReportsConditionTypeAndSyntaxErrors)
    {
        expectError("#if (config.level)\n#endif\n", DiagnosticKind::PreprocessorInvalidCondition);
        expectError("#if (+true == 1)\n#endif\n", DiagnosticKind::PreprocessorInvalidCondition);
        expectError("#if (1 == 1 == true)\n#endif\n", DiagnosticKind::PreprocessorExpectedToken);

        const auto EmptyNotIn = run("#if (1 !in [])\nconst OK: i32 = 1;\n#endif\n");
        EXPECT_TRUE(EmptyNotIn.succeeded());
        EXPECT_TRUE(Diagnostics.diagnostics().empty());

        expectError("#if (1 ! in [])\n#endif\n", DiagnosticKind::PreprocessorExpectedToken);
        expectError("#if (target.os ! in [TargetOS.Windows])\n#endif\n", DiagnosticKind::PreprocessorExpectedToken);
        expectError("#if (target.os in [TargetOS.Windows, BuildMode.Debug])\n#endif\n", DiagnosticKind::PreprocessorInvalidCondition);
        expectError("#if (target.os in [BuildMode.Debug]) #endif", DiagnosticKind::PreprocessorInvalidCondition, "does not match left operand type");
        expectError("#if (target.os != BuildMode.Debug) #endif", DiagnosticKind::PreprocessorInvalidCondition, "cannot compare incompatible types");
        expectError("#if (1 == true) #endif", DiagnosticKind::PreprocessorInvalidCondition, "cannot compare incompatible types");
        expectError("#if (ink.version <= 1) #endif", DiagnosticKind::PreprocessorInvalidCondition, "ordering comparison");
        expectError("#if (target.os < TargetOS.Linux)\n#endif\n", DiagnosticKind::PreprocessorInvalidCondition);
        expectError("#if (target.os == TargetOS.Macos)\n#endif\n", DiagnosticKind::PreprocessorInvalidCondition);
        expectError("#if (target.hasFeature(1))\n#endif\n", DiagnosticKind::PreprocessorInvalidCondition);
        expectError("#if (target.hasFeature()) #endif", DiagnosticKind::PreprocessorInvalidCondition, "exactly 1 string argument");
        expectError(R"(#if (target.hasFeature("avx2", "sse4")) #endif)", DiagnosticKind::PreprocessorInvalidCondition, "exactly 1 string argument");
    }

    // A missing or failed query diagnoses its whole call once, suppresses its branch and allows subsequent sections to run.
    TEST_F(PreprocessorTest, ReportsQueryFailuresAndRecoversAtNextSection)
    {
        std::size_t Calls = 0;
        const auto Fail = [&](std::span<const PreprocessorValue> Args) -> PreprocessorCallResult
        {
            ++Calls;
            return {std::nullopt, Args.empty() ? "" : "host query unavailable"};
        };
        ASSERT_TRUE(Env.defineFunction("host.probe", Fail));
        struct Case
        {
                const char* Call;
                const char* Message;
                std::size_t ExpectedCalls;
        };
        constexpr Case Cases[] = {
            {"missing()", "unknown preprocessor query function 'missing'", 0U},
            {"host.probe()", "preprocessor query function 'host.probe' failed", 1U},
            {"host.probe(version(1, 2, 3))", "host query unavailable", 1U},
        };
        for (const auto& Entry : Cases)
        {
            SCOPED_TRACE(Entry.Call);
            Calls = 0;
            const auto Source = std::string("#if (") + Entry.Call + ") bad #endif #if (true) kept #endif";
            const auto Output = expectError(Source, DiagnosticKind::PreprocessorInvalidCondition, Entry.Message);
            EXPECT_EQ(Calls, Entry.ExpectedCalls);
            ASSERT_EQ(Diagnostics.diagnostics().size(), 1U);
            const auto& Error = Diagnostics.diagnostics().front();
            EXPECT_EQ(Error.Source, Output.sourceId());
            EXPECT_EQ(core::sourceTextInRange(Source, Error.Span), Entry.Call);
            ASSERT_EQ(Output.tokens().size(), 2U);
            EXPECT_EQ(Output.raw(Output.tokens().front()), "kept");
            EXPECT_TRUE(Output.tokens().back().is(TokenKind::EndOfFile));
        }
        Calls = 0;
        expectConstant(run("#if (true || host.probe()) const OK = 1; #elif (missing()) bad #endif"), "OK");
        EXPECT_EQ(Calls, 0U);
    }

    // Negative 64-bit signed minimum literal parses cleanly only when '-' applies directly to the literal, rejecting '+/-' combinations and overflow.
    TEST_F(PreprocessorTest, HandlesSignedInt64BoundaryInConditions)
    {
        const auto Valid = run("#if (-9223372036854775808 < 0 && -0x8000000000000000 == -9223372036854775808)\nconst MIN_OK: i32 = 1;\n#endif\n");
        expectConstant(Valid, "MIN_OK");

        expectError("#if (9223372036854775808 == 0)\n#endif\n", DiagnosticKind::PreprocessorInvalidCondition);
        expectError("#if (-(9223372036854775808) == 0)\n#endif\n", DiagnosticKind::PreprocessorInvalidCondition);
        expectError("#if (-+9223372036854775808 == 0)\n#endif\n", DiagnosticKind::PreprocessorInvalidCondition);
        expectError("#if (-(-9223372036854775808) == 0)\n#endif\n", DiagnosticKind::PreprocessorInvalidCondition);
        expectError("#if (-9223372036854775809 < 0) #endif", DiagnosticKind::PreprocessorInvalidCondition, "out of 64-bit signed range");
        expectError("#if (18446744073709551616 > 0) #endif", DiagnosticKind::PreprocessorInvalidCondition, "out of 64-bit signed range");
        expectConstant(run("#if (true || 18446744073709551616 > 0) const SKIP = 1; #endif"), "SKIP");
    }

    // The same validated target determines the architecture and pointer width exposed to conditional compilation.
    TEST_F(PreprocessorTest, PublishesOnlyCoherentTargetWidths)
    {
        const auto Invalid = target::TargetContext::tryCreate(target::PointerWidth::Bits32, target::ByteOrder::LittleEndian, target::TargetArch::X86_64, target::TargetOS::Linux);
        ASSERT_FALSE(Invalid);
        EXPECT_EQ(Invalid.error(), target::TargetValidationError::ArchPointerWidthMismatch);
        const std::string Source = "#if (target.arch == TargetArch.X86_64 && target.pointerWidth == 32) const Wrong = 0; #elif (target.arch == TargetArch.X86_64 && target.pointerWidth == 64) const Wide = 1; #elif (target.arch == TargetArch.Unknown && target.pointerWidth == 32) const Narrow = 2; #endif";
        expectConstant(run(Source), "Wide");
        const auto Unknown = target::TargetContext::tryCreate(target::PointerWidth::Bits32, target::ByteOrder::BigEndian);
        ASSERT_TRUE(Unknown);
        Env.defineTarget(*Unknown);
        expectConstant(run(Source), "Narrow");
    }

    // Standard environment construction injects canonical TargetContext enums, TargetBackend, RISC-V architectures, version components, and build modes.
    TEST_F(PreprocessorTest, StandardEnvironmentPopulatesTargetContextAndVersionSymbols)
    {
        const auto RiscV64Target = target::TargetContext::tryCreate(target::TargetArch::RiscV64, target::TargetOS::Linux);
        ASSERT_TRUE(RiscV64Target);
        const auto RiscVEnv = PreprocessorEnvironment::createStandard({.Target = *RiscV64Target, .Mode = BuildMode::Release, .InkVersion = core::Version(1, 3, 5)});
        ASSERT_TRUE(RiscVEnv.has_value());
        const auto RiscVOut = runWith("#if (target.os == TargetOS.Linux && target.arch == TargetArch.RiscV64 && target.backend == TargetBackend.AOT && target.pointerWidth == 64 && target.byteOrder == ByteOrder.LittleEndian && build.mode == BuildMode.Release && !target.hasFeature(\"avx2\") && ink.version == version(1, 3, 5) && ink.version.major == 1 && ink.version.minor == 3 && ink.version.patch == 5)\nconst RISCV_OK: i32 = 1;\n#endif\n", *RiscVEnv);
        expectConstant(RiscVOut, "RISCV_OK");

        const auto MacArmTarget = target::TargetContext::tryCreate(target::TargetArch::AArch64, target::TargetOS::MacOS);
        ASSERT_TRUE(MacArmTarget);
        const auto MacArmEnv = PreprocessorEnvironment::createStandard({.Target = *MacArmTarget});
        ASSERT_TRUE(MacArmEnv.has_value());
        const auto MacArmOut = runWith("#if (target.os == TargetOS.MacOS && target.arch == TargetArch.AArch64 && target.backend == TargetBackend.AOT && target.os !in [TargetOS.Windows, TargetOS.Linux, TargetOS.Unknown, TargetOS.None] && target.arch !in [TargetArch.X86, TargetArch.X86_64, TargetArch.Unknown, TargetArch.RiscV32, TargetArch.RiscV64] && build.mode == BuildMode.Debug)\nconst MAC_ARM_OK: i32 = 2;\n#endif\n", *MacArmEnv);
        expectConstant(MacArmOut, "MAC_ARM_OK");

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
        OptsA.Target = makeTarget({});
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
        expectConstant(UnicodeOut, "OK");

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

        OptsA.ConfigEntries = ConflictConfigBatch;
        const auto ConfigConflict = PreprocessorEnvironment::createStandard(OptsA);
        ASSERT_FALSE(ConfigConflict);
        EXPECT_EQ(ConfigConflict.error().Kind, PreprocessorKeyErrorKind::ConflictingDuplicate);
        EXPECT_EQ(ConfigConflict.error().Namespace, "config");
        EXPECT_EQ(ConfigConflict.error().CanonicalKey, utf8(u8"dup.\u00E9"));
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

        PreprocessorEnvironment WithEmptyTargetFeatures;
        WithEmptyTargetFeatures.defineTarget(makeTarget({}));
        EXPECT_TRUE(WithEmptyTargetFeatures.hasTargetFeatureQuery());
        const auto EmptyFeaturesDigest = WithEmptyTargetFeatures.computeDigest();
        ASSERT_TRUE(EmptyFeaturesDigest.has_value());
        EXPECT_NE(EmptyFeaturesDigest, BareDigestA);

        // Unordered duplicate target features normalize to identical digests.
        PreprocessorStandardOptions Opts1;
        Opts1.Target = makeTarget({"sse4", "avx2", "avx2"});
        PreprocessorStandardOptions Opts2;
        Opts2.Target = makeTarget({"avx2", "sse4"});
        const auto Env1 = PreprocessorEnvironment::createStandard(Opts1);
        const auto Env2 = PreprocessorEnvironment::createStandard(Opts2);
        ASSERT_TRUE(Env1.has_value());
        ASSERT_TRUE(Env2.has_value());
        EXPECT_EQ(Env1->computeDigest(), Env2->computeDigest());
        EXPECT_EQ(std::vector<std::string>(Env1->targetFeatures().begin(), Env1->targetFeatures().end()), (std::vector<std::string>{"avx2", "sse4"}));

        // Changing target features changes digest.
        Opts2.Target = makeTarget({"avx2"});
        const auto Env3 = PreprocessorEnvironment::createStandard(Opts2);
        ASSERT_TRUE(Env3.has_value());
        EXPECT_NE(Env1->computeDigest(), Env3->computeDigest());

        // Public defineFunction permanently marks the environment opaque even after defineTarget is called again.
        PreprocessorEnvironment CustomEnv = *Env1;
        EXPECT_FALSE(CustomEnv.hasOpaqueCustomFunction());
        ASSERT_TRUE(CustomEnv.computeDigest().has_value());
        ASSERT_TRUE(CustomEnv.defineFunction("custom.probe", [](std::span<const PreprocessorValue>) -> PreprocessorCallResult
                                             {
                                                 return {PreprocessorValue(true), {}};
                                             }));
        EXPECT_TRUE(CustomEnv.hasOpaqueCustomFunction());
        EXPECT_FALSE(CustomEnv.computeDigest().has_value());
        CustomEnv.defineTarget(Opts1.Target);
        EXPECT_TRUE(CustomEnv.hasOpaqueCustomFunction());
        EXPECT_FALSE(CustomEnv.computeDigest().has_value());
    }

    // The standard factory and direct target definition query the same enabled-feature snapshot after copying or rebinding.
    TEST_F(PreprocessorTest, TargetFeaturesComeOnlyFromTargetContext)
    {
        PreprocessorStandardOptions Options;
        Options.Target = makeTarget({"avx2", "sse4", "avx2"});
        const auto Standard = PreprocessorEnvironment::createStandard(Options);
        ASSERT_TRUE(Standard);
        PreprocessorEnvironment Manual;
        Manual.defineTarget(Options.Target);
        Manual.defineInkVersion(Options.InkVersion);
        Manual.defineBuildMode(Options.Mode);
        ASSERT_TRUE(Standard->computeDigest());
        EXPECT_EQ(Standard->computeDigest(), Manual.computeDigest());

        const auto Snapshot = Manual;
        Manual.defineTarget(makeTarget({}));
        const std::string Source = "#if (target.hasFeature(\"avx2\")) const A = 1; #else const B = 0; #endif";
        expectConstant(runWith(Source, *Standard), "A");
        expectConstant(runWith(Source, Snapshot), "A");
        expectConstant(runWith(Source, Manual), "B");
        EXPECT_NE(Manual.computeDigest(), Snapshot.computeDigest());
    }

    // Preprocessor values and config entries preserve the full range of accepted integers and keep bool distinct.
    TEST_F(PreprocessorTest, AcceptsOnlyLosslessIntegerSources)
    {
        static_assert(!std::constructible_from<PreprocessorValue, double>);
        static_assert(!std::constructible_from<PreprocessorConfigValue, double>);
        static_assert(!std::constructible_from<PreprocessorValue, std::uint64_t>);
        static_assert(!std::constructible_from<PreprocessorConfigValue, std::uint64_t>);

        constexpr auto Maximum = std::numeric_limits<std::uint32_t>::max();
        EXPECT_EQ(PreprocessorValue(Maximum), PreprocessorValue(std::int64_t{4294967295}));
        EXPECT_EQ(PreprocessorValue(-1), PreprocessorValue(std::int64_t{-1}));
        EXPECT_NE(PreprocessorValue(1), PreprocessorValue(true));
        ASSERT_TRUE(Env.defineConfig("maximum", PreprocessorConfigValue(Maximum)));
        ASSERT_TRUE(Env.defineConfig("minimum", PreprocessorConfigValue(std::numeric_limits<std::int64_t>::min())));
        expectConstant(run("#if (config.maximum == 4294967295 && config.minimum == -9223372036854775808) const Exact = 1; #endif"), "Exact");
    }

    // String literals, pointers and embedded NUL retain string semantics. Refusing an empty callback leaves the builtin intact.
    TEST_F(PreprocessorTest, RejectsEmptyCallbacksAndPreservesStringValueTypes)
    {
        const char* Text = "false";
        EXPECT_EQ(PreprocessorValue(Text), PreprocessorValue(std::string("false")));
        EXPECT_EQ(PreprocessorValue(""), PreprocessorValue(std::string{}));
        EXPECT_EQ(PreprocessorValue("a\0b"), PreprocessorValue(std::string("a\0b", 3)));
        EXPECT_NE(PreprocessorValue("false"), PreprocessorValue(true));
        ASSERT_TRUE(Env.defineConfig("empty", PreprocessorConfigValue("")));
        ASSERT_TRUE(Env.defineConfig("nul", PreprocessorConfigValue("a\0b")));
        ASSERT_TRUE(Env.defineConfig("word", PreprocessorConfigValue(Text)));
        ASSERT_TRUE(Env.defineFeature("flag", true));
        const auto Before = Env.computeDigest();
        ASSERT_TRUE(Before);
        EXPECT_FALSE(Env.defineFunction("target.hasFeature", {}));
        EXPECT_FALSE(Env.defineFunction("empty", {}));
        EXPECT_EQ(Env.findFunction("empty"), nullptr);
        EXPECT_EQ(Env.computeDigest(), Before);
        expectConstant(run(R"(#if (feature.flag && config.empty == "" && config.nul == "a\0b" && config.word == "false" && target.hasFeature("avx2")) const OK = 1; #endif)"), "OK");
    }

    // Exact duplicates and invalid identifiers are rejected without altering any already committed entries.
    TEST_F(PreprocessorTest, KeyFailurePreservesPreviouslyCommittedLayer)
    {
        const auto Before = Env.computeDigest();
        const std::pair<std::string, bool> Conflicts[] = {
            {"simd", false},
            {"newFeature", true},
            {"newFeature", false},
        };
        const auto Conflict = Env.defineFeatures(Conflicts);
        ASSERT_FALSE(Conflict);
        EXPECT_EQ(Conflict.error().Kind, PreprocessorKeyErrorKind::ConflictingDuplicate);
        EXPECT_EQ(Conflict.error().RawKey, "newFeature");
        EXPECT_FALSE(Env.defineConfig("render.class", PreprocessorConfigValue(false)));
        EXPECT_FALSE(Env.defineFeature(std::string_view("bad\0key", 7U), true));
        EXPECT_FALSE(Env.defineFeature("a\xFF", true));
        EXPECT_EQ(Env.computeDigest(), Before);
        expectConstant(run("#if (feature.simd) const KEPT = 1; #endif"), "KEPT");
    }

    // Preprocessing and parsing reject token buffers whose source buffer is not registered with the active context's SourceManager.
    TEST_F(PreprocessorTest, RejectsTokenBufferRegisteredWithDifferentSourceManager)
    {
        core::SourceManager OtherSources;
        core::DiagnosticEngine OtherDiagnostics;
        FrontendContext OtherContext(OtherSources, OtherDiagnostics);
        const auto ForeignLexed = frontend::test::tokenizeMemory(OtherContext, "const X: i32 = 42;\n");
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
        EXPECT_FALSE(ParsedFromForeignPreprocessed.Source.valid());
        EXPECT_EQ(ParsedFromForeignPreprocessed.SourceBuffer, nullptr);
        EXPECT_EQ(ParsedFromForeignPreprocessed.Root, nullptr);
    }

    // Preprocessor nesting limits are isolated per FrontendContext request without mutating process-global state.
    TEST_F(PreprocessorTest, ObservesPerRequestFrontendContextNestingLimits)
    {
        for (const std::string Source : {"#if (true) #if (true) #if (true) V #endif #endif #endif", "#if (!!!!true) V #endif", "#if (----1 == 1) V #endif"})
        {
            SCOPED_TRACE(Source);
            const auto Tight = runWithLimit(2U, Source);
            EXPECT_FALSE(Tight.succeeded());
            ASSERT_FALSE(Diagnostics.diagnostics().empty());
            ::ink::test::expectDiagnostic(Diagnostics.diagnostics()[0], DiagnosticKind::PreprocessorInvalidCondition);

            const auto Allowed = runWithLimit(8U, Source);
            ASSERT_TRUE(Allowed.succeeded());
            ASSERT_EQ(Allowed.tokens().size(), 2U);
            EXPECT_EQ(Allowed.raw(Allowed.tokens().front()), "V");
            EXPECT_TRUE(Diagnostics.diagnostics().empty());
        }
    }

    // Leaves use no extra depth. Each unary, grouping, call or list uses one level even when the expression is short-circuited.
    TEST_F(PreprocessorTest, CountsAllUnaryAndExpressionDescentsEqually)
    {
        expectConstant(runWithLimit(1U, "#if (true) const OK = 1; #endif"), "OK");
        for (const std::string Expr : {"+1 == 1", "-1 < 0", "-9223372036854775808 < 0", "!false", "(true)", "1 in [1]", "target.hasFeature(\"avx2\")", "true || !false"})
        {
            SCOPED_TRACE(Expr);
            const std::string Source = "#if (" + Expr + ") const OK = 1; #endif";
            expectConstant(runWithLimit(2U, Source), "OK");
            const auto Rejected = runWithLimit(1U, Source);
            EXPECT_FALSE(Rejected.succeeded());
            ASSERT_FALSE(Diagnostics.diagnostics().empty());
            ::ink::test::expectDiagnostic(Diagnostics.diagnostics().front(), DiagnosticKind::PreprocessorInvalidCondition);
        }
    }

    // An over-depth section cannot activate its parent's skipped queries. Recovery reaches the next independent condition.
    TEST_F(PreprocessorTest, SkipsCompleteOverDepthSectionWithoutEvaluatingInactiveQueries)
    {
        std::size_t Calls = 0;
        ASSERT_TRUE(Env.defineFunction("probe", [&](std::span<const PreprocessorValue>) -> PreprocessorCallResult
                                       {
                                           ++Calls;
                                           return {PreprocessorValue(true), {}};
                                       }));
        // The inactive sibling's probe() uses depth 3. Only the fourth nested #if is over budget.
        const auto Output = runWithLimit(3U, "#if(false) #if(true) #if(true) #if(true) #if(probe()) #else unused #endif #endif #endif #endif #if(probe()) #endif #endif #if(probe()) kept #endif");
        EXPECT_FALSE(Output.succeeded());
        ASSERT_EQ(Diagnostics.diagnostics().size(), 1U);
        EXPECT_EQ(Diagnostics.diagnostics().front().Kind, DiagnosticKind::PreprocessorInvalidCondition);
        EXPECT_EQ(Calls, 1U);
        ASSERT_EQ(Output.tokens().size(), 2U);
        EXPECT_EQ(Output.raw(Output.tokens().front()), "kept");
    }

    // A rejected expression aborts its section, even after a short circuit or #elif. No callback runs while unwinding the expression or skipping the remaining branches.
    TEST_F(PreprocessorTest, RecoversAfterOverDepthConditionWithoutCascadingErrors)
    {
        std::size_t Calls = 0;
        ASSERT_TRUE(Env.defineFunction("probe", [&](std::span<const PreprocessorValue>) -> PreprocessorCallResult
                                       {
                                           ++Calls;
                                           return {PreprocessorValue(true), {}};
                                       }));
        for (const std::string Header : {"#if(true || !!false)", "#if(false) #elif(probe(true || !false))", "#if(true in [!false])", "#if(false) #elif((!false))"})
        {
            SCOPED_TRACE(Header);
            Calls = 0;
            const auto Output = runWithLimit(2U, Header + " bad #elif(probe()) #if(true) hidden #endif #else other #endif #if(probe()) kept #endif");
            EXPECT_FALSE(Output.succeeded());
            ASSERT_EQ(Diagnostics.diagnostics().size(), 1U);
            EXPECT_EQ(Diagnostics.diagnostics().front().Kind, DiagnosticKind::PreprocessorInvalidCondition);
            EXPECT_EQ(Calls, 1U);
            ASSERT_EQ(Output.tokens().size(), 2U);
            EXPECT_EQ(Output.raw(Output.tokens().front()), "kept");
        }
    }

    // Skipping an over-budget expression up to EOF must still report the unmatched #if at its original location.
    TEST_F(PreprocessorTest, ReportsUnterminatedSectionDuringDepthRecovery)
    {
        const std::string Source = "  #if ((true)) bad";
        const auto Output = runWithLimit(1U, Source);
        EXPECT_FALSE(Output.succeeded());
        ASSERT_EQ(Output.tokens().size(), 1U);
        EXPECT_TRUE(Output.tokens().front().is(TokenKind::EndOfFile));
        ASSERT_EQ(Diagnostics.diagnostics().size(), 2U);
        const auto& Depth = Diagnostics.diagnostics().front();
        ::ink::test::expectDiagnostic(Depth, DiagnosticKind::PreprocessorInvalidCondition);
        EXPECT_EQ(Depth.Span, core::SourceRange::fromByteOffsets(7U, 8U));
        const auto& Unterminated = Diagnostics.diagnostics().back();
        ::ink::test::expectDiagnostic(Unterminated, DiagnosticKind::PreprocessorUnterminatedConditional);
        EXPECT_EQ(Unterminated.Span, core::SourceRange::fromByteOffsets(Source.size(), Source.size()));
        ASSERT_EQ(Unterminated.Related.size(), 1U);
        const auto& Note = Unterminated.Related.front();
        EXPECT_EQ(Note.Kind, DiagnosticRelatedKind::UnclosedPreprocessorDirective);
        EXPECT_EQ(Note.Source, Output.sourceId());
        EXPECT_EQ(Note.Span, core::SourceRange::fromByteOffsets(2U, 5U));
    }

    // Concurrent requests with different limits preserve the serial AST and diagnostic kinds and ranges on every iteration.
    TEST_F(PreprocessorTest, ConcurrentRequestsIsolateFrontendLimitsAndDiagnostics)
    {
        const std::string NestedSource = "#if (true)\n#if (true)\n#if (true)\nconst V: i32 = ((((1))));\n#endif\n#endif\n#endif\n";
        struct Outcome
        {
                bool Lexed = false;
                bool Preprocessed = false;
                bool Parsed = false;
                std::size_t ItemCount = 0;
                std::vector<std::pair<DiagnosticKind, core::SourceRange>> Errors;

                bool operator==(const Outcome&) const = default;
        };
        const auto RunRequest = [&](core::FrontendConfigLimits Limits)
        {
            core::SourceManager LocalSources;
            core::DiagnosticEngine LocalEngine;
            core::CollectingDiagnosticConsumer LocalDiags;
            LocalEngine.addConsumer(LocalDiags);
            FrontendContext LocalContext(LocalSources, LocalEngine, Limits);
            const auto Lexed = frontend::test::tokenizeMemory(LocalContext, NestedSource);
            const auto Out = preprocess(LocalContext, Lexed, Env);
            const auto Parsed = parser::parse(LocalContext, Out);
            Outcome Result;
            Result.Lexed = Lexed.succeeded();
            Result.Preprocessed = Out.succeeded();
            Result.Parsed = Parsed.Succeeded;
            if (Parsed.Succeeded && Parsed.Root != nullptr)
            {
                Result.ItemCount = Parsed.Root->Items.size();
            }
            for (const auto& Entry : LocalDiags.diagnostics())
            {
                Result.Errors.emplace_back(Entry.Kind, Entry.Span);
            }
            return Result;
        };

        const std::array<core::FrontendConfigLimits, 3> Requests = {{
            {2U, 64U},
            {16U, 64U},
            {16U, 4U},
        }};
        std::array<Outcome, Requests.size()> Serial;
        for (std::size_t Index = 0; Index < Requests.size(); ++Index)
        {
            Serial[Index] = RunRequest(Requests[Index]);
            ASSERT_TRUE(Serial[Index].Lexed);
        }
        ASSERT_FALSE(Serial[0].Preprocessed);
        ASSERT_FALSE(Serial[0].Errors.empty());
        EXPECT_EQ(Serial[0].Errors.front().first, DiagnosticKind::PreprocessorInvalidCondition);
        ASSERT_TRUE(Serial[1].Parsed);
        EXPECT_EQ(Serial[1].ItemCount, 1U);
        EXPECT_TRUE(Serial[1].Errors.empty());
        ASSERT_TRUE(Serial[2].Preprocessed);
        ASSERT_FALSE(Serial[2].Parsed);
        ASSERT_FALSE(Serial[2].Errors.empty());
        EXPECT_EQ(Serial[2].Errors.front().first, DiagnosticKind::ParserNestingLimitExceeded);

        std::barrier Start(static_cast<std::ptrdiff_t>(Requests.size()));
        std::array<bool, Requests.size()> Matched{};
        std::array<std::thread, Requests.size()> Workers;
        for (std::size_t Index = 0; Index < Workers.size(); ++Index)
        {
            Workers[Index] = std::thread([&, Index]()
                                         {
                                             Start.arrive_and_wait();
                                             for (int Iter = 0; Iter < 32; ++Iter)
                                             {
                                                 if (RunRequest(Requests[Index]) != Serial[Index])
                                                 {
                                                     return;
                                                 }
                                             }
                                             Matched[Index] = true;
                                         });
        }
        for (auto& Worker : Workers)
        {
            Worker.join();
        }
        for (std::size_t Index = 0; Index < Matched.size(); ++Index)
        {
            EXPECT_TRUE(Matched[Index]) << Index;
        }
    }

    // Trailing garbage in a condition header never activates the malformed #if branch, and empty conditions report valid non-reversed spans.
    TEST_F(PreprocessorTest, TrailingTokensAndEmptyConditionHeadersDoNotActivateMalformedBranch)
    {
        {
            const auto Out = run("#if (true + 1) const A: i32 = 1; #else const B: i32 = 2; #endif");
            EXPECT_FALSE(Out.succeeded());
            ASSERT_FALSE(Diagnostics.diagnostics().empty());
            EXPECT_EQ(Diagnostics.diagnostics().front().Kind, DiagnosticKind::PreprocessorExpectedToken);
            bool SawA = false;
            for (const auto& Entry : Out.tokens())
            {
                if (Out.raw(Entry) == "A")
                {
                    SawA = true;
                }
            }
            EXPECT_FALSE(SawA);
        }

        {
            const auto Out = run("#if (1 + 2) const A: i32 = 1; #endif");
            EXPECT_FALSE(Out.succeeded());
            ASSERT_FALSE(Diagnostics.diagnostics().empty());
            EXPECT_EQ(Diagnostics.diagnostics().front().Kind, DiagnosticKind::PreprocessorExpectedToken);
        }

        {
            const auto Out = run("#if () const A: i32 = 1; #endif");
            EXPECT_FALSE(Out.succeeded());
            ASSERT_FALSE(Diagnostics.diagnostics().empty());
            for (const auto& Entry : Diagnostics.diagnostics())
            {
                EXPECT_LE(Entry.Span.getBegin(), Entry.Span.getEnd());
            }
        }
    }

    // Recovery skips nested parentheses in malformed headers and stops before the next directive if ')' is missing.
    TEST_F(PreprocessorTest, MalformedHeaderRecoveryPreservesLaterDirectives)
    {
        for (const std::string Header : {"#if (true + (missing())) bad", "#if (true + (missing()) bad"})
        {
            SCOPED_TRACE(Header);
            const auto Output = expectError(Header + " #elif (true) kept #else skipped #endif tail", DiagnosticKind::PreprocessorExpectedToken);
            ASSERT_EQ(Diagnostics.diagnostics().size(), 1U);
            EXPECT_EQ(core::sourceTextInRange(Header, Diagnostics.diagnostics().front().Span), "+");
            ASSERT_EQ(Output.tokens().size(), 3U);
            EXPECT_EQ(Output.raw(Output.tokens()[0]), "kept");
            EXPECT_EQ(Output.raw(Output.tokens()[1]), "tail");
            EXPECT_TRUE(Output.tokens()[2].is(TokenKind::EndOfFile));
        }
    }

    // Custom preprocessor functions reject invalid paths, normalize NFC segments, and clear stale target feature metadata when overriding target.hasFeature.
    TEST_F(PreprocessorTest, DefineFunctionValidatesNormalizesAndUpdatesTargetFeatureMetadata)
    {
        const auto Before = Env.computeDigest();
        ASSERT_TRUE(Before.has_value());
        const auto AlwaysTrue = [](std::span<const PreprocessorValue>) -> PreprocessorCallResult
        {
            return {PreprocessorValue(true), {}};
        };

        EXPECT_FALSE(Env.defineFunction("", AlwaysTrue));
        EXPECT_FALSE(Env.defineFunction(".leading", AlwaysTrue));
        EXPECT_FALSE(Env.defineFunction("trailing.", AlwaysTrue));
        EXPECT_FALSE(Env.defineFunction("bad..dots", AlwaysTrue));
        EXPECT_FALSE(Env.defineFunction("render.class", AlwaysTrue));
        EXPECT_FALSE(Env.hasOpaqueCustomFunction());
        EXPECT_EQ(Env.computeDigest(), Before);

        // NFD "e\u0301" normalizes to NFC "\u00E9" so calls using NFC spelling match.
        const std::string NfcPath = std::string(reinterpret_cast<const char*>(u8"custom.caf\u00E9"));
        const std::string NfdPath = std::string(reinterpret_cast<const char*>(u8"custom.cafe\u0301"));
        ASSERT_TRUE(Env.defineFunction(NfdPath, AlwaysTrue));
        EXPECT_NE(Env.findFunction(NfcPath), nullptr);
        EXPECT_TRUE(Env.hasOpaqueCustomFunction());
        EXPECT_FALSE(Env.computeDigest().has_value());

        ASSERT_TRUE(Env.hasTargetFeatureQuery());
        ASSERT_TRUE(Env.defineFunction("target.hasFeature", AlwaysTrue));
        EXPECT_FALSE(Env.hasTargetFeatureQuery());
        EXPECT_TRUE(Env.targetFeatures().empty());
    }

    // Builtin version() rejects wrong arity, non-integer arguments, negative values, and uint32 overflow, while malformed headers fail cleanly.
    TEST_F(PreprocessorTest, RejectsInvalidVersionArgumentsAndMalformedDirectiveHeaders)
    {
        for (const char* BadVersion : {
                 "#if (ink.version == version(1, 2)) #endif",
                 "#if (ink.version == version(1, 2, 3, 4)) #endif",
                 "#if (ink.version == version(\"1\", 2, 3)) #endif",
                 "#if (ink.version == version(-1, 0, 0)) #endif",
                 "#if (ink.version == version(4294967296, 0, 0)) #endif",
             })
        {
            expectError(BadVersion, DiagnosticKind::PreprocessorInvalidCondition);
        }

        for (const char* BadHeader : {
                 "#if true #endif",
                 "#if (true) #elif false #endif",
                 "#if (true",
             })
        {
            expectError(BadHeader, DiagnosticKind::PreprocessorExpectedToken);
        }
    }

    // Invalid short-circuited arguments suppress only the affected host query, including nested calls.
    TEST_F(PreprocessorTest, RejectsMalformedArgumentsBeforeInvokingHostQueries)
    {
        std::size_t Calls = 0;
        ASSERT_TRUE(Env.defineFunction("probe", [&](std::span<const PreprocessorValue>) -> PreprocessorCallResult
                                       {
                                           ++Calls;
                                           return {PreprocessorValue(true), {}};
                                       }));

        expectError("#if (probe(true || )) #endif", DiagnosticKind::PreprocessorExpectedToken);
        expectError("#if (probe(1, false && )) #endif", DiagnosticKind::PreprocessorExpectedToken);
        expectError("#if (probe(probe(true || ))) #endif", DiagnosticKind::PreprocessorExpectedToken);
        EXPECT_EQ(Calls, 0U);

        expectError("#if (probe(true || )) #endif #if (probe(true || missing)) #endif", DiagnosticKind::PreprocessorExpectedToken);
        EXPECT_EQ(Calls, 1U);
        expectConstant(run("#if (probe(1 in ((([1, 2, 3]))))) const Valid = 1; #endif"), "Valid");
        EXPECT_EQ(Calls, 2U);
    }

    // Syntax errors inside short-circuited logical branches never activate the malformed #if branch or invoke nested callbacks, and !in/unterminated notes preserve exact metadata.
    TEST_F(PreprocessorTest, ShortCircuitedSyntaxErrorsNeverActivateMalformedBranch)
    {
        std::size_t SideEffectCalls = 0;
        ASSERT_TRUE(Env.defineFunction("probe.touch", [&](std::span<const PreprocessorValue>) -> PreprocessorCallResult
                                       {
                                           ++SideEffectCalls;
                                           return {PreprocessorValue(true), {}};
                                       }));

        for (const char* Malformed : {
                 "#if (true || ) #if (probe.touch()) const BAD: i32 = 1; #endif #endif",
                 "#if (true || foo.) #if (probe.touch()) const BAD: i32 = 1; #endif #endif",
                 "#if (true || ()) #if (probe.touch()) const BAD: i32 = 1; #endif #endif",
                 "#if (true || !) #if (probe.touch()) const BAD: i32 = 1; #endif #endif",
                 "#if (true || [1 + ]) #if (probe.touch()) const BAD: i32 = 1; #endif #endif",
             })
        {
            SCOPED_TRACE(Malformed);
            SideEffectCalls = 0;
            const auto Out = run(Malformed);
            EXPECT_FALSE(Out.succeeded());
            EXPECT_EQ(SideEffectCalls, 0U);
            for (const auto& Entry : Out.tokens())
            {
                EXPECT_NE(Out.raw(Entry), "BAD");
            }
            ASSERT_FALSE(Diagnostics.diagnostics().empty());
            ::ink::test::expectDiagnostic(Diagnostics.diagnostics().front(), DiagnosticKind::PreprocessorExpectedToken);
        }

        // '!in' diagnostics name '!in' accurately instead of hardcoding 'in'.
        {
            const auto Out = run("#if ([1] !in [1]) #endif");
            EXPECT_FALSE(Out.succeeded());
            ASSERT_EQ(Diagnostics.diagnostics().size(), 1U);
            ::ink::test::expectDiagnostic(Diagnostics.diagnostics().front(), DiagnosticKind::PreprocessorInvalidCondition);
            const auto Formatted = core::DiagnosticFormatter{}.format(Diagnostics.diagnostics().front());
            EXPECT_NE(Formatted.Message.find("'!in'"), std::string::npos);
        }
        {
            const auto Out = run("#if (1 !in 2) #endif");
            EXPECT_FALSE(Out.succeeded());
            ASSERT_EQ(Diagnostics.diagnostics().size(), 1U);
            ::ink::test::expectDiagnostic(Diagnostics.diagnostics().front(), DiagnosticKind::PreprocessorInvalidCondition);
            const auto Formatted = core::DiagnosticFormatter{}.format(Diagnostics.diagnostics().front());
            EXPECT_NE(Formatted.Message.find("'!in'"), std::string::npos);
        }

        // Unterminated conditional related note explicitly carries the source ID.
        {
            const auto Out = run("#if (true) const X: i32 = 1;");
            EXPECT_FALSE(Out.succeeded());
            ASSERT_EQ(Diagnostics.diagnostics().size(), 1U);
            const auto& Diag = Diagnostics.diagnostics().front();
            ::ink::test::expectDiagnostic(Diag, DiagnosticKind::PreprocessorUnterminatedConditional);
            ASSERT_EQ(Diag.Related.size(), 1U);
            EXPECT_EQ(Diag.Related.front().Source, Diag.Source);
            EXPECT_TRUE(Diag.Related.front().Source.valid());
        }
    }

    // PreprocessorEnvironment isolates digest domains across value types and embedded NULs, accepts string_view values, and rejects malformed lists returned by custom functions.
    TEST_F(PreprocessorTest, DigestIsolationStringViewValuesAndCustomFunctionListValidation)
    {
        const std::string_view ViewText = "alpha";
        const PreprocessorValue ViewValue(ViewText);
        EXPECT_TRUE(ViewValue.isString());
        EXPECT_EQ(std::get<std::string>(ViewValue.Storage), "alpha");

        const PreprocessorConfigValue ConfigView(ViewText);
        EXPECT_EQ(std::get<std::string>(ConfigView.Storage), "alpha");

        PreprocessorEnvironment BoolEnv;
        ASSERT_TRUE(BoolEnv.defineConfig("mode", PreprocessorConfigValue(true)).has_value());
        PreprocessorEnvironment IntEnv;
        ASSERT_TRUE(IntEnv.defineConfig("mode", PreprocessorConfigValue(std::int64_t{1})).has_value());
        PreprocessorEnvironment StrEnv;
        ASSERT_TRUE(StrEnv.defineConfig("mode", PreprocessorConfigValue(std::string_view("1"))).has_value());
        EXPECT_NE(BoolEnv.computeDigest(), IntEnv.computeDigest());
        EXPECT_NE(IntEnv.computeDigest(), StrEnv.computeDigest());
        EXPECT_NE(BoolEnv.computeDigest(), StrEnv.computeDigest());

        // Embedded NUL bytes distinguish strings in the environment digest.
        PreprocessorEnvironment NulEnvA;
        ASSERT_TRUE(NulEnvA.defineConfig("raw", PreprocessorConfigValue(std::string("a\0b", 3U))).has_value());
        PreprocessorEnvironment NulEnvB;
        ASSERT_TRUE(NulEnvB.defineConfig("raw", PreprocessorConfigValue(std::string("a\0c", 3U))).has_value());
        EXPECT_NE(NulEnvA.computeDigest(), NulEnvB.computeDigest());

        // Custom functions returning nested or heterogeneous lists are rejected with PreprocessorInvalidCondition.
        ASSERT_TRUE(Env.defineFunction("bad.nested", [](std::span<const PreprocessorValue>) -> PreprocessorCallResult
                                       {
                                           PreprocessorList Inner;
                                           Inner.push_back(PreprocessorValue(std::int64_t{1}));
                                           PreprocessorList Outer;
                                           Outer.push_back(PreprocessorValue(std::move(Inner)));
                                           return {PreprocessorValue(std::move(Outer)), {}};
                                       }));
        ASSERT_TRUE(Env.defineFunction("bad.mixed", [](std::span<const PreprocessorValue>) -> PreprocessorCallResult
                                       {
                                           PreprocessorList Mixed;
                                           Mixed.push_back(PreprocessorValue(std::int64_t{1}));
                                           Mixed.push_back(PreprocessorValue(std::string_view("two")));
                                           return {PreprocessorValue(std::move(Mixed)), {}};
                                       }));

        for (const char* Source : {
                 "#if (1 in bad.nested()) const X: i32 = 1; #endif",
                 "#if (1 in bad.mixed()) const X: i32 = 1; #endif",
             })
        {
            expectError(Source, DiagnosticKind::PreprocessorInvalidCondition);
        }
    }
} // namespace ink::frontend::preprocessor::test
