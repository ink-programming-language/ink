#include "../frontend_test_support.h"
#include "ink/frontend/ast/ast_visitor.h"
#include "ink/frontend/parser/parser.h"
#include "ink/frontend/preprocessor/preprocessor.h"
#include "ink/target/target_context.h"

#include <string>
#include <string_view>

namespace ink::frontend::parser::test
{
    class FrontendIntegrationTest : public frontend::test::FrontendTestFixture
    {
        protected:
            struct PipelineResult
            {
                    core::SourceId Source;
                    bool LexSucceeded = false;
                    bool PreprocessSucceeded = false;
                    ParsedUnit Parsed;
                    std::vector<core::Diagnostic> Reported;
            };

            PipelineResult runPipeline(const std::string& SourceText, target::TargetArch Arch, target::TargetOS OS)
            {
                Diagnostics.clear();
                PipelineResult Result;
                const auto Target = target::TargetContext::tryCreate(Arch, OS);
                EXPECT_TRUE(Target);
                if (!Target)
                {
                    return Result;
                }
                const auto EnvExpected = preprocessor::PreprocessorEnvironment::createStandard({.Target = *Target});
                EXPECT_TRUE(EnvExpected.has_value());
                if (!EnvExpected)
                {
                    return Result;
                }
                const auto SourceResult = Sources.tryAddSource("target_branch.ink", SourceText);
                EXPECT_TRUE(SourceResult.has_value());
                if (!SourceResult.has_value())
                {
                    return Result;
                }
                Result.Source = *SourceResult;
                const auto Lexed = tokenizer::tokenizeSource(Context, Result.Source);
                Result.LexSucceeded = Lexed.succeeded();
                if (!Lexed.succeeded())
                {
                    Result.Reported = Diagnostics.diagnostics();
                    return Result;
                }
                const auto Preprocessed = preprocessor::preprocess(Context, Lexed, *EnvExpected);
                Result.PreprocessSucceeded = Preprocessed.succeeded();
                if (!Preprocessed.succeeded())
                {
                    Result.Reported = Diagnostics.diagnostics();
                    return Result;
                }
                Result.Parsed = parse(Context, Preprocessed);
                Result.Reported = Diagnostics.diagnostics();
                return Result;
            }
    };

    // Even inside an inactive branch, a bad numeric suffix stops lexing. Neither downstream stage may consume the completed prefix or diagnose it again.
    TEST_F(FrontendIntegrationTest, RejectsFailedTokenPrefixesBeforeBranchSelection)
    {
        const preprocessor::PreprocessorEnvironment Env;
        for (const std::string Text : {"var x = 12abc", "#if (false)\nvar x = 12abc;\n#endif\n"})
        {
            SCOPED_TRACE(Text);
            Diagnostics.clear();
            const auto Lexed = tokenizer::tryTokenize(Context, Text);
            ASSERT_TRUE(Lexed.has_value());
            ASSERT_FALSE(Lexed->succeeded());
            ASSERT_FALSE(Lexed->tokens().empty());
            EXPECT_EQ(Lexed->tokens().back().Kind, tokenizer::TokenKind::Assign);
            const auto Original = Diagnostics.diagnostics();
            ASSERT_EQ(Original.size(), 1U);
            ::ink::test::expectDiagnostic(Original.front(), core::DiagnosticKind::InvalidNumericSuffix);
            EXPECT_EQ(Original.front().Source, Lexed->sourceId());
            const auto Begin = Text.find("12abc");
            EXPECT_EQ(Original.front().Span, core::SourceRange::fromByteOffsets(Begin, Begin + 5U));

            const auto Pruned = preprocessor::preprocess(Context, *Lexed, Env);
            EXPECT_FALSE(Pruned.succeeded());
            EXPECT_TRUE(Pruned.tokens().empty());
            EXPECT_EQ(Pruned.sourceBuffer(), nullptr);
            EXPECT_EQ(Pruned.payloadArena(), nullptr);
            EXPECT_EQ(Diagnostics.diagnostics(), Original);
            const auto Unit = parse(Context, Pruned);
            EXPECT_FALSE(Unit.Succeeded);
            EXPECT_EQ(Unit.Root, nullptr);
            EXPECT_EQ(Diagnostics.diagnostics(), Original);
        }
    }

    // The preprocessor can recover a complete declaration and EOF after a stray directive, but the parser must reject the failed result even with a usable token stream.
    TEST_F(FrontendIntegrationTest, RejectsRecoveredPreprocessorOutputWithoutCascadingErrors)
    {
        const auto Lexed = frontend::test::tokenizeMemory(Context, "#endif\nfunc ok() -> void {}");
        ASSERT_TRUE(Lexed.succeeded());
        ASSERT_TRUE(Diagnostics.diagnostics().empty());
        const auto Pruned = preprocessor::preprocess(Context, Lexed, {});
        ASSERT_FALSE(Pruned.succeeded());
        ASSERT_GT(Pruned.tokens().size(), 1U);
        EXPECT_EQ(Pruned.raw(Pruned.tokens().front()), "func");
        EXPECT_EQ(Pruned.tokens().back().Kind, tokenizer::TokenKind::EndOfFile);
        const auto Original = Diagnostics.diagnostics();
        ASSERT_EQ(Original.size(), 1U);
        ::ink::test::expectDiagnostic(Original.front(), core::DiagnosticKind::PreprocessorUnexpectedDirective);
        EXPECT_EQ(Original.front().Source, Lexed.sourceId());
        EXPECT_EQ(Original.front().Span, core::SourceRange::fromByteOffsets(0, 6));

        const auto Unit = parse(Context, Pruned);
        EXPECT_FALSE(Unit.Succeeded);
        EXPECT_EQ(Unit.Root, nullptr);
        EXPECT_EQ(Unit.SourceBuffer, nullptr);
        EXPECT_FALSE(Unit.Source.valid());
        EXPECT_EQ(Diagnostics.diagnostics(), Original);
    }

    // Single-byte mutations exercise failures at each stage. All diagnostic spans stay in the original buffer and only successful preprocessing permits a tree.
    TEST_F(FrontendIntegrationTest, KeepsDiagnosticsInBoundsAcrossSingleByteMutations)
    {
        const std::string Seed = "#if (true)\r\nfunc f(x: i32) -> i32 { return x + 1; }\r\n#endif";
        const preprocessor::PreprocessorEnvironment Env;
        for (std::size_t Index = 0; Index < Seed.size(); ++Index)
        {
            SCOPED_TRACE(Index);
            for (const char Replacement : {' ', ')', ']', '#', '\xFF'})
            {
                SCOPED_TRACE(Replacement);
                auto Text = Seed;
                Text[Index] = Replacement;
                Diagnostics.clear();
                const auto Lexed = frontend::test::tokenizeMemory(Context, Text);
                const auto Pruned = preprocessor::preprocess(Context, Lexed, Env);
                const auto Unit = parse(Context, Pruned);
                EXPECT_EQ(Unit.Root != nullptr, Pruned.succeeded());
                EXPECT_EQ(Unit.Succeeded, Diagnostics.diagnostics().empty());
                const auto Whole = core::SourceRange::fromByteOffsets(0, Text.size());
                for (const auto& Entry : Diagnostics.diagnostics())
                {
                    EXPECT_EQ(Entry.Source, Lexed.sourceId());
                    EXPECT_TRUE(Whole.fullyContains(Entry.Span));
                    for (const auto& Note : Entry.Related)
                    {
                        // A note without its own source inherits the primary diagnostic's source.
                        EXPECT_EQ(Note.Source.valid() ? Note.Source : Entry.Source, Lexed.sourceId());
                        EXPECT_TRUE(Whole.fullyContains(Note.Span));
                    }
                }
            }
        }
    }

    // End-to-end frontend integration: the same source file passes Tokenizer -> Preprocessor -> Parser under two supported targets, preserving only the selected branch's function with original file byte offsets.
    TEST_F(FrontendIntegrationTest, SelectsDistinctFunctionDeclarationsAcrossTargetsAndPreservesOriginalSpans)
    {
        const std::string Source = R"(#if (target.os == TargetOS.Windows && target.arch == TargetArch.X86_64)
public func winEntry() -> i32 { return 1; }
#elif (target.os == TargetOS.Linux && target.arch == TargetArch.AArch64)
public func linuxArmEntry() -> i32 { return 2; }
#else
public func fallbackEntry() -> i32 { return 0; }
#endif
)";

        const auto WinResult = runPipeline(Source, target::TargetArch::X86_64, target::TargetOS::Windows);
        ASSERT_TRUE(WinResult.LexSucceeded);
        ASSERT_TRUE(WinResult.PreprocessSucceeded);
        ASSERT_TRUE(WinResult.Parsed.Succeeded);
        EXPECT_TRUE(WinResult.Reported.empty());
        ASSERT_NE(WinResult.Parsed.Root, nullptr);
        ASSERT_EQ(WinResult.Parsed.Root->Items.size(), 1U);
        const auto* WinFn = ast::dynCast<ast::FuncDecl>(WinResult.Parsed.Root->Items[0]);
        ASSERT_NE(WinFn, nullptr);
        EXPECT_EQ(WinFn->Name.kind(), ast::DeclNameKind::Identifier);
        EXPECT_EQ(WinResult.Parsed.Context.nameText(WinFn->Name.identifier()), "winEntry");
        EXPECT_EQ(WinFn->Introducer.Source, WinResult.Source);
        EXPECT_EQ(Source.substr(WinFn->Introducer.Span.getBegin().getByteOffset(), WinFn->Introducer.Span.size()), "func");
        EXPECT_EQ(Source.substr(WinFn->Name.Span.getBegin().getByteOffset(), WinFn->Name.Span.size()), "winEntry");

        const auto LinuxResult = runPipeline(Source, target::TargetArch::AArch64, target::TargetOS::Linux);
        ASSERT_TRUE(LinuxResult.LexSucceeded);
        ASSERT_TRUE(LinuxResult.PreprocessSucceeded);
        ASSERT_TRUE(LinuxResult.Parsed.Succeeded);
        EXPECT_TRUE(LinuxResult.Reported.empty());
        ASSERT_NE(LinuxResult.Parsed.Root, nullptr);
        ASSERT_EQ(LinuxResult.Parsed.Root->Items.size(), 1U);
        const auto* LinuxFn = ast::dynCast<ast::FuncDecl>(LinuxResult.Parsed.Root->Items[0]);
        ASSERT_NE(LinuxFn, nullptr);
        EXPECT_EQ(LinuxFn->Name.kind(), ast::DeclNameKind::Identifier);
        EXPECT_EQ(LinuxResult.Parsed.Context.nameText(LinuxFn->Name.identifier()), "linuxArmEntry");
        EXPECT_EQ(LinuxFn->Introducer.Source, LinuxResult.Source);
        EXPECT_EQ(Source.substr(LinuxFn->Introducer.Span.getBegin().getByteOffset(), LinuxFn->Introducer.Span.size()), "func");
        EXPECT_EQ(Source.substr(LinuxFn->Name.Span.getBegin().getByteOffset(), LinuxFn->Name.Span.size()), "linuxArmEntry");
    }

    // End-to-end frontend integration: a lexically valid function signature syntax error inside one target branch produces a parse diagnostic only when that branch is selected.
    TEST_F(FrontendIntegrationTest, ReportsSyntaxErrorOnlyWhenFaultySignatureBranchIsSelected)
    {
        const std::string Source = R"(#if (target.os == TargetOS.Windows && target.arch == TargetArch.X86_64)
public func healthyWin() -> i32 { return 42; }
#elif (target.os == TargetOS.Linux && target.arch == TargetArch.AArch64)
public func brokenLinux(a: i32) -> { return 0; }
#endif
)";

        const auto WinResult = runPipeline(Source, target::TargetArch::X86_64, target::TargetOS::Windows);
        ASSERT_TRUE(WinResult.LexSucceeded);
        ASSERT_TRUE(WinResult.PreprocessSucceeded);
        ASSERT_TRUE(WinResult.Parsed.Succeeded);
        EXPECT_TRUE(WinResult.Reported.empty());
        ASSERT_NE(WinResult.Parsed.Root, nullptr);
        ASSERT_EQ(WinResult.Parsed.Root->Items.size(), 1U);
        const auto* WinFn = ast::dynCast<ast::FuncDecl>(WinResult.Parsed.Root->Items[0]);
        ASSERT_NE(WinFn, nullptr);
        EXPECT_EQ(WinResult.Parsed.Context.nameText(WinFn->Name.identifier()), "healthyWin");

        const auto LinuxResult = runPipeline(Source, target::TargetArch::AArch64, target::TargetOS::Linux);
        ASSERT_TRUE(LinuxResult.LexSucceeded);
        ASSERT_TRUE(LinuxResult.PreprocessSucceeded);
        EXPECT_FALSE(LinuxResult.Parsed.Succeeded);
        ASSERT_FALSE(LinuxResult.Reported.empty());
        bool FoundExpectedTypeDiag = false;
        const std::size_t BrokenBraceOffset = Source.find("{ return 0; }");
        ASSERT_NE(BrokenBraceOffset, std::string::npos);
        for (const core::Diagnostic& Entry : LinuxResult.Reported)
        {
            if (Entry.Kind == core::DiagnosticKind::ParserUnexpectedToken || Entry.Kind == core::DiagnosticKind::ParserExpectedToken)
            {
                FoundExpectedTypeDiag = true;
                EXPECT_EQ(Entry.Source, LinuxResult.Source);
                EXPECT_EQ(Entry.Span.getBegin().getByteOffset(), BrokenBraceOffset);
            }
        }
        EXPECT_TRUE(FoundExpectedTypeDiag);
    }
} // namespace ink::frontend::parser::test
