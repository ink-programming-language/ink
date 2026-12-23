#ifndef INK_TESTCASE_PARSER_TEST_SUPPORT_H
#define INK_TESTCASE_PARSER_TEST_SUPPORT_H

#include "../diagnostic_coverage.h"
#include "ink/core/diagnostic/diagnostic_consumer.h"
#include "ink/core/diagnostic/diagnostic_engine.h"
#include "ink/core/source/source_manager.h"
#include "ink/frontend/ast/ast_dumper.h"
#include "ink/frontend/ast/ast_visitor.h"
#include "ink/frontend/context.h"
#include "ink/frontend/parser/parser.h"
#include "ink/frontend/preprocessor/preprocessor.h"
#include "ink/frontend/tokenizer/tokenizer.h"

#include <gtest/gtest.h>

#include <string>
#include <string_view>
#include <utility>

namespace ink::frontend::parser::test
{
    using core::DiagnosticKind;
    using core::DiagnosticRelatedKind;

    class ParserTest : public testing::Test
    {
        protected:
            ParserTest()
                : Context(Sources, DiagnosticEngine)
            {
                DiagnosticEngine.addConsumer(Diagnostics);
            }

            ParsedUnit parseSource(std::string Source)
            {
                Diagnostics.clear();
                const auto Lexed = tokenizer::tokenize(Context, std::move(Source));
                EXPECT_TRUE(Lexed.succeeded());
                const auto Preprocessed = preprocessor::preprocess(Context, Lexed, PreprocessorEnv);
                EXPECT_TRUE(Preprocessed.succeeded());
                return parse(Context, Preprocessed);
            }

            std::string dumpSource(std::string Source)
            {
                const auto Unit = parseSource(std::move(Source));
                EXPECT_TRUE(Unit.Succeeded);
                EXPECT_TRUE(Diagnostics.diagnostics().empty());
                if (Unit.Root == nullptr)
                {
                    return {};
                }
                return ast::dumpAst(*Unit.Root);
            }

            std::string dumpExprSource(std::string ExprSource)
            {
                const auto Unit = parseSource("const V: i32 = " + std::move(ExprSource) + ";");
                EXPECT_TRUE(Unit.Succeeded);
                EXPECT_TRUE(Diagnostics.diagnostics().empty());
                if (Unit.Root == nullptr || Unit.Root->Items.empty())
                {
                    return {};
                }
                const auto* Var = ast::dynCast<ast::VarDecl>(Unit.Root->Items[0]);
                if (Var == nullptr || Var->Bindings.empty() || Var->Bindings[0].Init == nullptr)
                {
                    return {};
                }
                return ast::dumpExpr(*Var->Bindings[0].Init);
            }

            std::string dumpTypeSource(std::string TypeSource)
            {
                const auto Unit = parseSource("const V: " + std::move(TypeSource) + ";");
                EXPECT_TRUE(Unit.Succeeded);
                EXPECT_TRUE(Diagnostics.diagnostics().empty());
                if (Unit.Root == nullptr || Unit.Root->Items.empty())
                {
                    return {};
                }
                const auto* Var = ast::dynCast<ast::VarDecl>(Unit.Root->Items[0]);
                if (Var == nullptr || Var->Bindings.empty() || Var->Bindings[0].Type == nullptr)
                {
                    return {};
                }
                return ast::dumpType(*Var->Bindings[0].Type);
            }

            std::string dumpFuncBody(std::string BodySource)
            {
                const auto Unit = parseSource("func f() -> void {\n" + std::move(BodySource) + "\n}");
                EXPECT_TRUE(Unit.Succeeded);
                EXPECT_TRUE(Diagnostics.diagnostics().empty());
                if (Unit.Root == nullptr || Unit.Root->Items.empty())
                {
                    return {};
                }
                const auto* Fn = ast::dynCast<ast::FuncDecl>(Unit.Root->Items[0]);
                if (Fn == nullptr || Fn->Body == nullptr)
                {
                    return {};
                }
                return ast::dumpStmt(*Fn->Body);
            }

            void expectHasDiagnostic(std::string Source, DiagnosticKind ExpectedKind)
            {
                SCOPED_TRACE(Source);
                const auto Unit = parseSource(std::move(Source));
                EXPECT_FALSE(Unit.Succeeded);
                for (const core::Diagnostic& Entry : Diagnostics.diagnostics())
                {
                    if (Entry.Kind == ExpectedKind)
                    {
                        ::ink::test::expectDiagnostic(Entry, ExpectedKind);
                        return;
                    }
                }
                ADD_FAILURE() << "Expected diagnostic " << core::diagnosticKindName(ExpectedKind) << " (got " << Diagnostics.diagnostics().size() << " diagnostics)";
            }

            core::SourceManager Sources;
            core::DiagnosticEngine DiagnosticEngine;
            FrontendContext Context;
            core::CollectingDiagnosticConsumer Diagnostics;
            preprocessor::PreprocessorEnvironment PreprocessorEnv;
    };
} // namespace ink::frontend::parser::test

#endif
