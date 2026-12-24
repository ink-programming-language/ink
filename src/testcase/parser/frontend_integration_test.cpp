#include "../frontend_test_support.h"
#include "ink/frontend/ast/ast_visitor.h"
#include "ink/frontend/parser/parser.h"
#include "ink/frontend/preprocessor/preprocessor.h"
#include "ink/target/target_context.h"

#include <string>
#include <string_view>

namespace ink::frontend::parser::test
{
    namespace
    {
        target::TargetContext makeWindowsX64Target()
        {
            return target::TargetContext(target::PointerWidth::Bits64, target::ByteOrder::LittleEndian, target::TargetArch::X86_64, target::TargetOS::Windows);
        }

        target::TargetContext makeLinuxAArch64Target()
        {
            return target::TargetContext(target::PointerWidth::Bits64, target::ByteOrder::LittleEndian, target::TargetArch::AArch64, target::TargetOS::Linux);
        }
    } // namespace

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

            PipelineResult runPipeline(const std::string& SourceText, const target::TargetContext& Target)
            {
                Diagnostics.clear();
                preprocessor::PreprocessorStandardOptions StdOptions;
                StdOptions.Target = Target;
                const auto EnvExpected = preprocessor::PreprocessorEnvironment::createStandard(StdOptions);
                EXPECT_TRUE(EnvExpected.has_value());

                PipelineResult Result;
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

        const auto WinResult = runPipeline(Source, makeWindowsX64Target());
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

        const auto LinuxResult = runPipeline(Source, makeLinuxAArch64Target());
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

        const auto WinResult = runPipeline(Source, makeWindowsX64Target());
        ASSERT_TRUE(WinResult.LexSucceeded);
        ASSERT_TRUE(WinResult.PreprocessSucceeded);
        ASSERT_TRUE(WinResult.Parsed.Succeeded);
        EXPECT_TRUE(WinResult.Reported.empty());
        ASSERT_NE(WinResult.Parsed.Root, nullptr);
        ASSERT_EQ(WinResult.Parsed.Root->Items.size(), 1U);
        const auto* WinFn = ast::dynCast<ast::FuncDecl>(WinResult.Parsed.Root->Items[0]);
        ASSERT_NE(WinFn, nullptr);
        EXPECT_EQ(WinResult.Parsed.Context.nameText(WinFn->Name.identifier()), "healthyWin");

        const auto LinuxResult = runPipeline(Source, makeLinuxAArch64Target());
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
