#ifndef INK_TESTCASE_PARSER_TEST_SUPPORT_H
#define INK_TESTCASE_PARSER_TEST_SUPPORT_H

#include "../frontend_test_support.h"
#include "ink/frontend/ast/ast_dumper.h"
#include "ink/frontend/ast/ast_visitor.h"
#include "ink/frontend/parser/parser.h"
#include "ink/frontend/preprocessor/preprocessor.h"

#include <string>
#include <string_view>
#include <utility>

namespace ink::frontend::parser::test
{
    using core::DiagnosticKind;
    using core::DiagnosticRelatedKind;

    class ParserTest : public frontend::test::FrontendTestFixture
    {
        protected:
            ParsedUnit parseSource(std::string Source)
            {
                Diagnostics.clear();
                const auto Lexed = frontend::test::tokenizeMemory(Context, std::move(Source));
                EXPECT_TRUE(Lexed.succeeded());
                const auto Preprocessed = preprocessor::preprocess(Context, Lexed, PreprocessorEnv);
                EXPECT_TRUE(Preprocessed.succeeded());
                return parse(Context, Preprocessed);
            }

            std::pair<ParsedUnit, ParsedCodeSlot> parseQuoteSlot(std::string QuoteSource, ast::CodeSlotKind Slot, ast::ASTContext* ReplayContext = nullptr)
            {
                ParsedUnit Unit = parseSource("const Q: i32 = " + std::move(QuoteSource) + ";");
                EXPECT_TRUE(Unit.Succeeded);
                EXPECT_TRUE(Diagnostics.diagnostics().empty());
                if (Unit.Root == nullptr || Unit.Root->Items.empty())
                {
                    return {std::move(Unit), ParsedCodeSlot{}};
                }
                const auto* Var = ast::dynCast<ast::VarDecl>(Unit.Root->Items[0]);
                if (Var == nullptr || Var->Bindings.empty() || !ast::isa<ast::QuoteExpr>(Var->Bindings[0].Init))
                {
                    return {std::move(Unit), ParsedCodeSlot{}};
                }
                const auto* Quote = ast::cast<ast::QuoteExpr>(Var->Bindings[0].Init);
                Diagnostics.clear();
                ast::ASTContext& TargetContext = ReplayContext != nullptr ? *ReplayContext : Unit.Context;
                ParsedCodeSlot SlotResult = parseCodeSlot(Context, TargetContext, Slot, Quote->Tokens, Unit.Source, Quote->getSourceRange());
                return {std::move(Unit), SlotResult};
            }

            std::pair<ParsedUnit, ParsedCodeSlot> replayQuoteBody(ast::CodeSlotKind Slot, std::string Body, ast::ASTContext* ReplayContext = nullptr)
            {
                return parseQuoteSlot("quote[CodeKind." + std::string(ast::codeSlotKindName(Slot)) + "] {\n" + std::move(Body) + "\n}", Slot, ReplayContext);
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

            void expectContainsDiagnostic(DiagnosticKind ExpectedKind) const
            {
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

            void expectHasDiagnostic(std::string Source, DiagnosticKind ExpectedKind)
            {
                SCOPED_TRACE(Source);
                const auto Unit = parseSource(std::move(Source));
                EXPECT_FALSE(Unit.Succeeded);
                expectContainsDiagnostic(ExpectedKind);
            }

            void expectSingleDiagnostic(std::string Source, DiagnosticKind ExpectedKind)
            {
                SCOPED_TRACE(Source);
                const auto Unit = parseSource(std::move(Source));
                EXPECT_FALSE(Unit.Succeeded);
                ASSERT_EQ(Diagnostics.diagnostics().size(), 1U);
                ::ink::test::expectDiagnostic(Diagnostics.diagnostics().front(), ExpectedKind);
            }

            preprocessor::PreprocessorEnvironment PreprocessorEnv;
    };
} // namespace ink::frontend::parser::test

#endif
