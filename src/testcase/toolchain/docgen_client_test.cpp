#include "../diagnostic_coverage.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/diagnostic/diagnostic_formatter.h"
#include "ink/core/source/source_manager.h"
#include "ink/frontend/context.h"
#include "ink/frontend/parser/parser.h"
#include "ink/frontend/preprocessor/preprocessor.h"
#include "ink/frontend/tokenizer/tokenizer.h"
#include "ink/sema/diagnostics/lint_registry.h"
#include "ink/sema/driver/sema_driver.h"
#include "ink/sema/session/sema_context.h"
#include "ink/sema/session/sema_session.h"
#include "ink/target/target_context.h"
#include "ink/toolchain/docgen/doc_builder.h"
#include "ink/toolchain/docgen/doc_model.h"
#include "ink/toolchain/docgen/doc_renderer.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace ink::toolchain::docgen::test
{
    namespace
    {
        struct ParsedAndChecked
        {
                core::SourceManager Sources;
                core::CollectingDiagnosticConsumer Collector;
                std::unique_ptr<core::DiagnosticEngine> Diag;
                std::unique_ptr<core::ScopedDiagnosticConsumer> Sub;
                std::unique_ptr<frontend::FrontendContext> Frontend;
                target::TargetContext Target = target::TargetContext::native();
                std::unique_ptr<sema::SemaContext> SemaCtx;
                std::unique_ptr<sema::SemaSession> Session;
                core::SourceId SrcId;
                std::vector<core::SourceRange> LineComments;
                std::vector<sema::ModuleId> Modules;
                std::vector<frontend::parser::ParsedUnit> Units;
        };

        std::unique_ptr<ParsedAndChecked> checkSingleModule(std::string_view PkgName, const std::string& Code)
        {
            auto Ctx = std::make_unique<ParsedAndChecked>();
            Ctx->Diag = std::make_unique<core::DiagnosticEngine>(Ctx->Sources);
            Ctx->Sub = std::make_unique<core::ScopedDiagnosticConsumer>(*Ctx->Diag, Ctx->Collector);

            auto Src = Ctx->Sources.tryAddSource(std::string(PkgName) + ".ink", Code);
            EXPECT_TRUE(Src.has_value());
            Ctx->SrcId = *Src;

            Ctx->Frontend = std::make_unique<frontend::FrontendContext>(Ctx->Sources, *Ctx->Diag);
            frontend::tokenizer::CollectingLineCommentReceiver CommentRec;
            frontend::tokenizer::TokenizeOptions TokOpts;
            TokOpts.LineComments = &CommentRec;
            auto TokBuf = frontend::tokenizer::tokenizeSource(*Ctx->Frontend, Ctx->SrcId, TokOpts);
            EXPECT_TRUE(TokBuf.succeeded());
            for (const auto& Rec : CommentRec.comments())
            {
                Ctx->LineComments.push_back(Rec.Span);
            }

            frontend::preprocessor::PreprocessorStandardOptions PreOpts;
            auto Env = frontend::preprocessor::PreprocessorEnvironment::createStandard(PreOpts);
            EXPECT_TRUE(Env.has_value());
            auto PreBuf = frontend::preprocessor::preprocess(*Ctx->Frontend, TokBuf, *Env);
            EXPECT_TRUE(PreBuf.succeeded());

            auto Unit = frontend::parser::parse(*Ctx->Frontend, PreBuf);
            EXPECT_TRUE(Unit.Succeeded);
            const auto* AstRoot = Unit.Root;
            Ctx->Units.push_back(std::move(Unit));

            Ctx->SemaCtx = std::make_unique<sema::SemaContext>(*Ctx->Frontend, core::SemaConfigLimits{}, sema::LintRegistry::defaultInstance());
            sema::SemaSessionOptions SessOpts;
            SessOpts.CurrentPackageName = std::string(PkgName);
            SessOpts.Mode = sema::BootstrapMode::BuildingBuiltin;
            Ctx->Session = std::make_unique<sema::SemaSession>(*Ctx->SemaCtx, Ctx->Target, std::move(SessOpts));

            auto ModRes = Ctx->Session->registerSourceModule(std::string(PkgName), std::string(PkgName), std::string(PkgName) + ".ink", false, Ctx->SrcId, AstRoot);
            EXPECT_TRUE(ModRes.has_value());
            Ctx->Modules.push_back(*ModRes);

            sema::SemaDriver Driver(*Ctx->Session);
            auto Out = Driver.compilePackage(Ctx->Modules);
            if (!Out.Succeeded)
            {
                for (const auto& D : Ctx->Collector.diagnostics())
                {
                    ADD_FAILURE() << core::diagnosticCode(D.Kind) << ": " << core::formatDiagnosticMessage(D).Message;
                }
            }
            EXPECT_TRUE(Out.Succeeded);
            return Ctx;
        }
    } // namespace

    // Verify DocCommentExtractor attaches contiguous /// blocks through attributes, rejects blank-line interruptions, preserves OriginalLines byte spans, resolves ink: links with ?sig= overload disambiguation, flags broken & unverified links, and renders HTML/Markdown/JSON.
    TEST(DocgenClientTest, ExtractsDocsValidatesLinksAndRendersFormats)
    {
        const std::string Code =
            "/// Reads health points.\n"
            "/// See [helper](ink:demo.helper) and [overloaded](ink:demo.over?sig=public%20func%20over%28x%3A%20i32%29%20-%3E%20i32).\n"
            "/// Also ignore ordinary [url](demo.helper) and `[code](ink:demo.missing)`.\n"
            "/// Broken link: [bad](ink:demo.does_not_exist).\n"
            "/// Ambiguous overload: [ambig](ink:demo.over).\n"
            "public func hp() -> i32 { return 100; }\n"
            "\n"
            "/// Detached comment\n"
            "\n"
            "public func helper() -> i32 { return 1; }\n"
            "\n"
            "/// Overload i32\n"
            "public func over(x: i32) -> i32 { return x; }\n"
            "\n"
            "/// Overload i64\n"
            "public func over(x: i64) -> i64 { return x; }\n";

        auto Checked = checkSingleModule("demo", Code);

        // Missing extractor must fail buildFromSession (never silently treat as 0 docs).
        {
            DocModelBuilder NoExt(nullptr);
            DocBuildOptions Opts;
            auto ErrRes = NoExt.buildFromSession(*Checked->Session, Checked->Modules, Opts);
            EXPECT_FALSE(ErrRes.has_value());
            ink::test::expectDiagnostic(ErrRes.error(), core::DiagnosticKind::ToolDocCheckIncomplete);
        }

        const std::array<DocSourceInput, 1U> Inputs{DocSourceInput{Checked->SrcId, Checked->LineComments}};
        DocCommentExtractor Extractor(Checked->Sources, Inputs);
        DocModelBuilder Builder(&Extractor);
        DocBuildOptions Opts;
        Opts.CheckCrossLinks = true;
        auto ModelRes = Builder.buildFromSession(*Checked->Session, Checked->Modules, Opts);
        ASSERT_TRUE(ModelRes.has_value());
        const auto& Model = *ModelRes;

        const DocItemEntry* HpItem = nullptr;
        const DocItemEntry* HelperItem = nullptr;
        for (const auto& Item : Model.Items)
        {
            if (Item.DisplayName == "hp")
            {
                HpItem = &Item;
            }
            if (Item.DisplayName == "helper")
            {
                HelperItem = &Item;
            }
        }
        ASSERT_NE(HpItem, nullptr);
        ASSERT_NE(HelperItem, nullptr);

        // `hp` attaches through #[inline], preserves exact OriginalLines, resolves 2 links, rejects 2 invalid links (broken + ambiguous).
        EXPECT_EQ(HpItem->DocMarkdown.Status, DocBodyStatus::Present);
        ASSERT_EQ(HpItem->DocMarkdown.OriginalLines.size(), 5U);
        EXPECT_EQ(core::sourceTextInRange(Code, HpItem->DocMarkdown.OriginalLines[0]), "Reads health points.");
        EXPECT_EQ(HpItem->ResolvedLinks.size(), 2U);
        EXPECT_EQ(HpItem->InvalidLinks.size(), 2U);

        // `helper` had a blank line after its comment -> Absent (NOT Unavailable!).
        EXPECT_EQ(HelperItem->DocMarkdown.Status, DocBodyStatus::Absent);
        EXPECT_TRUE(Model.UnverifiedItems.empty());

        // Render HTML, Markdown, and JSON to temp directories.
        const auto TmpDir = std::filesystem::temp_directory_path() / "ink_docgen_client_test_out";
        std::error_code Ec;
        std::filesystem::remove_all(TmpDir, Ec);

        const std::array<DocPackageModel, 1U> Pkgs{Model};
        ASSERT_TRUE(createDocRenderer(DocOutputFormat::Html)->render(Pkgs, (TmpDir / "html").string(), "").has_value());
        ASSERT_TRUE(createDocRenderer(DocOutputFormat::Markdown)->render(Pkgs, (TmpDir / "md").string(), "").has_value());
        ASSERT_TRUE(createDocRenderer(DocOutputFormat::Json)->render(Pkgs, (TmpDir / "json").string(), "").has_value());

        EXPECT_TRUE(std::filesystem::is_regular_file(TmpDir / "html" / "index.html"));
        EXPECT_TRUE(std::filesystem::is_regular_file(TmpDir / "html" / "search-index.json"));
        EXPECT_TRUE(std::filesystem::is_regular_file(TmpDir / "html" / "demo.html"));
        EXPECT_TRUE(std::filesystem::is_regular_file(TmpDir / "md" / "SUMMARY.md"));
        EXPECT_TRUE(std::filesystem::is_regular_file(TmpDir / "json" / "docs.json"));

        std::filesystem::remove_all(TmpDir, Ec);
    }
} // namespace ink::toolchain::docgen::test
