#include "parser_test_support.h"

namespace ink::frontend::parser::test
{
    namespace
    {
        std::string dumpDecls(std::span<ast::Decl* const> Decls)
        {
            std::string Out;
            for (std::size_t Index = 0; Index < Decls.size(); ++Index)
            {
                if (Index > 0)
                {
                    Out.push_back(' ');
                }
                Out.append(ast::dumpDecl(*Decls[Index]));
            }
            return Out;
        }
    } // namespace

    // Async functions, templated static async methods, explicit interface impls, interface default/abstract methods, comptime+async combinations, and async lambdas produce identical ASTs across direct source and quote replay.
    TEST_F(ParserTest, ParsesAsyncDeclarationsAndLambdasIdenticallyInDirectAndQuoteReplay)
    {
        const std::string DeclSource = "async func f() -> Task[i32] { async func inner() -> Task[i32] { return await g(); } return await inner(); }\nasync func extFetch() -> Task[i32];\ncomptime async func ca() -> Task[i32] { return await g(); }\nasync comptime func ac() -> Task[i32] { return await g(); }\nstruct Service : M.I[i32] {\n    template[T: type] public static async func load(x: T) -> Task[T] { return await fetch(x); }\n    async func M.I[i32].run(&self) -> Task[i32] { return await g(); }\n}\ninterface Runner {\n    async func step(&self) -> Task[i32];\n    async func runDefault(&self) -> Task[i32] { return await self.step(); }\n    comptime async func ctAsync(&self) -> Task[i32];\n}\nconst F: i32 = async lambda(x) => await f(x);\nconst G: i32 = comptime async lambda(x) => await f(x);\nconst H: i32 = async comptime lambda(x) => await f(x);\n";

        const auto DirectUnit = parseSource(DeclSource);
        ASSERT_TRUE(DirectUnit.Succeeded);
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        const std::string DirectDump = dumpDecls(DirectUnit.Root->Items);

        const auto QuoteUnit = parseSource("const Q: i32 = quote[CodeKind.Decl] {\n" + DeclSource + "};");
        ASSERT_TRUE(QuoteUnit.Succeeded);
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        const auto* Quote = ast::cast<ast::QuoteExpr>(ast::cast<ast::VarDecl>(QuoteUnit.Root->Items[0])->Bindings[0].Init);
        ast::ASTContext ReplaySlotContext;
        const ParsedCodeSlot ReplaySlot = parseCodeSlot(Context, ReplaySlotContext, ast::CodeSlotKind::Decl, Quote->Tokens, QuoteUnit.Source, Quote->getSourceRange());
        ASSERT_TRUE(ReplaySlot.Succeeded);
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        EXPECT_EQ(dumpDecls(ReplaySlot.Decls), DirectDump);

        const auto* TopAsync = ast::cast<ast::FuncDecl>(DirectUnit.Root->Items[0]);
        EXPECT_TRUE(TopAsync->modifiers().IsAsync);
        EXPECT_FALSE(TopAsync->modifiers().IsGenerator);
        EXPECT_TRUE(TopAsync->modifiers().AsyncSpan.isValid());
        EXPECT_EQ(TopAsync->Introducer.Source, DirectUnit.Source);
        EXPECT_NE(TopAsync->Introducer.PrePruneOrdinal, tokenizer::Token::InvalidPrePruneOrdinal);

        const auto* AsyncLambdaVar = ast::cast<ast::VarDecl>(DirectUnit.Root->Items[6]);
        const auto* AsyncLambda = ast::cast<ast::LambdaExpr>(AsyncLambdaVar->Bindings[0].Init);
        EXPECT_TRUE(AsyncLambda->IsAsync);
        EXPECT_TRUE(AsyncLambda->AsyncSpan.isValid());
        EXPECT_NE(AsyncLambda->Introducer.PrePruneOrdinal, tokenizer::Token::InvalidPrePruneOrdinal);
    }

    // Generator and async generator functions work across all function slots in direct and quote replay, while invalid modifier orders ('generator async func', 'generator lambda') are rejected identically in both modes.
    TEST_F(ParserTest, ParsesGeneratorsAndRejectsInvalidModifierOrdersInDirectAndQuoteReplay)
    {
        const std::string DeclSource = "generator func nums() -> Generator[i32] { yield 1; yield; }\nasync generator func stream() -> AsyncGenerator[i32] { yield await next(); }\ncomptime generator func ctGen() -> Generator[i32];\ncomptime async generator func ctAsyncGen() -> AsyncGenerator[i32];\nasync comptime generator func acGen() -> AsyncGenerator[i32];\nstruct S {\n    public static async generator func items() -> AsyncGenerator[i32] { yield *p; }\n    generator func iter(&self) -> Generator[i32] { yield 0; }\n}\ninterface Stream {\n    async generator func poll(&self) -> AsyncGenerator[i32];\n    comptime async generator func ctPoll(&self) -> AsyncGenerator[i32];\n}\n";

        const auto DirectUnit = parseSource(DeclSource);
        ASSERT_TRUE(DirectUnit.Succeeded);
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        const std::string DirectDump = dumpDecls(DirectUnit.Root->Items);

        const auto QuoteUnit = parseSource("const Q: i32 = quote[CodeKind.Decl] {\n" + DeclSource + "};");
        ASSERT_TRUE(QuoteUnit.Succeeded);
        const auto* Quote = ast::cast<ast::QuoteExpr>(ast::cast<ast::VarDecl>(QuoteUnit.Root->Items[0])->Bindings[0].Init);
        ast::ASTContext ReplaySlotContext;
        const ParsedCodeSlot ReplaySlot = parseCodeSlot(Context, ReplaySlotContext, ast::CodeSlotKind::Decl, Quote->Tokens, QuoteUnit.Source, Quote->getSourceRange());
        ASSERT_TRUE(ReplaySlot.Succeeded);
        EXPECT_EQ(dumpDecls(ReplaySlot.Decls), DirectDump);

        const auto* StreamFn = ast::cast<ast::FuncDecl>(DirectUnit.Root->Items[1]);
        EXPECT_TRUE(StreamFn->modifiers().IsAsync);
        EXPECT_TRUE(StreamFn->modifiers().IsGenerator);
        EXPECT_TRUE(StreamFn->modifiers().GeneratorSpan.isValid());

        // Reject 'generator async func', 'generator comptime func', 'generator lambda', 'async generator lambda', and 'comptime generator lambda' in both direct and replay modes.
        for (const char* BadDecl : {
                 "generator async func bad() -> void {}",
                 "generator comptime func bad() -> void {}",
                 "async generator comptime func bad() -> void {}",
                 "const L: i32 = generator lambda(x) => x;",
                 "const L: i32 = async generator lambda(x) => x;",
                 "const L: i32 = comptime generator lambda(x) => x;",
             })
        {
            SCOPED_TRACE(BadDecl);
            expectHasDiagnostic(BadDecl, DiagnosticKind::ParserInvalidModifier);

            const auto BadQuoteUnit = parseSource(std::string("const Q: i32 = quote[CodeKind.Decl] { ") + BadDecl + " };");
            ASSERT_TRUE(BadQuoteUnit.Succeeded);
            const auto* BadQuote = ast::cast<ast::QuoteExpr>(ast::cast<ast::VarDecl>(BadQuoteUnit.Root->Items[0])->Bindings[0].Init);
            Diagnostics.clear();
            ast::ASTContext BadReplayContext;
            const ParsedCodeSlot BadReplay = parseCodeSlot(Context, BadReplayContext, ast::CodeSlotKind::Decl, BadQuote->Tokens, BadQuoteUnit.Source, BadQuote->getSourceRange());
            EXPECT_FALSE(BadReplay.Succeeded);
            bool FoundInvalidMod = false;
            for (const core::Diagnostic& Entry : Diagnostics.diagnostics())
            {
                if (Entry.Kind == DiagnosticKind::ParserInvalidModifier)
                {
                    FoundInvalidMod = true;
                    break;
                }
            }
            EXPECT_TRUE(FoundInvalidMod);
        }
    }

    // YieldStmt (empty, deref, await), 'for await' loops (labeled and reference-bound), and AwaitExpr precedence/ranges parse identically in direct source, inactive comptime if branches, and quote replay.
    TEST_F(ParserTest, ParsesYieldForAwaitAndAwaitPrecedenceInDirectAndQuoteReplay)
    {
        const std::string BodySource = "yield;\nyield *p;\nyield await next();\nouter: for await (x in items()) {}\nfor await (&x in items()) {}\nconst a = await f().x;\nconst b = (await f()).x;\nconst r = lo..await hi();\ncomptime if (false) { yield await next(); _ = await g(); }\n";

        const auto DirectUnit = parseSource("func f() -> void {\n" + BodySource + "}");
        ASSERT_TRUE(DirectUnit.Succeeded);
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        const auto* Fn = ast::cast<ast::FuncDecl>(DirectUnit.Root->Items[0]);
        ASSERT_EQ(Fn->Body->Statements.size(), 9U);

        const auto* EmptyYield = ast::cast<ast::YieldStmt>(Fn->Body->Statements[0]);
        EXPECT_EQ(EmptyYield->Value, nullptr);
        EXPECT_TRUE(EmptyYield->Keyword.Span.isValid());
        EXPECT_NE(EmptyYield->Keyword.PrePruneOrdinal, tokenizer::Token::InvalidPrePruneOrdinal);

        const auto* DerefYield = ast::cast<ast::YieldStmt>(Fn->Body->Statements[1]);
        ASSERT_NE(DerefYield->Value, nullptr);
        EXPECT_TRUE(ast::isa<ast::UnaryExpr>(DerefYield->Value));

        const auto* AwaitYield = ast::cast<ast::YieldStmt>(Fn->Body->Statements[2]);
        ASSERT_NE(AwaitYield->Value, nullptr);
        const auto* YieldAwaitExpr = ast::dynCast<ast::AwaitExpr>(AwaitYield->Value);
        ASSERT_NE(YieldAwaitExpr, nullptr);
        EXPECT_TRUE(YieldAwaitExpr->Keyword.Span.isValid());
        EXPECT_NE(YieldAwaitExpr->Keyword.PrePruneOrdinal, tokenizer::Token::InvalidPrePruneOrdinal);

        const auto* LabeledForAwait = ast::cast<ast::LabeledStmt>(Fn->Body->Statements[3]);
        const auto* ForAwait1 = ast::cast<ast::ForStmt>(LabeledForAwait->Body);
        ASSERT_TRUE(ForAwait1->Await.has_value());
        EXPECT_TRUE(ForAwait1->Await->Span.isValid());
        EXPECT_NE(ForAwait1->Await->PrePruneOrdinal, tokenizer::Token::InvalidPrePruneOrdinal);
        EXPECT_TRUE(ForAwait1->Header.isForIn());

        const auto* ForAwait2 = ast::cast<ast::ForStmt>(Fn->Body->Statements[4]);
        ASSERT_TRUE(ForAwait2->Await.has_value());
        ASSERT_NE(ForAwait2->Header.forIn(), nullptr);
        EXPECT_EQ(ForAwait2->Header.forIn()->RefModifier, ast::RefModifierKind::Ref);

        // 'await f().x' has AwaitExpr outermost; '(await f()).x' has MemberAccessExpr outermost; 'lo..await hi()' parses await as range upper bound.
        const auto* AwaitMemberVar = ast::cast<ast::VarDecl>(ast::cast<ast::DeclStmt>(Fn->Body->Statements[5])->Declaration);
        const auto* AwaitOuter = ast::dynCast<ast::AwaitExpr>(AwaitMemberVar->Bindings[0].Init);
        ASSERT_NE(AwaitOuter, nullptr);
        EXPECT_TRUE(ast::isa<ast::MemberAccessExpr>(AwaitOuter->Operand));

        const auto* ParenAwaitVar = ast::cast<ast::VarDecl>(ast::cast<ast::DeclStmt>(Fn->Body->Statements[6])->Declaration);
        const auto* MemberOuter = ast::dynCast<ast::MemberAccessExpr>(ParenAwaitVar->Bindings[0].Init);
        ASSERT_NE(MemberOuter, nullptr);
        EXPECT_TRUE(ast::isa<ast::ParenExpr>(MemberOuter->Base));

        const auto* RangeAwaitVar = ast::cast<ast::VarDecl>(ast::cast<ast::DeclStmt>(Fn->Body->Statements[7])->Declaration);
        const auto* RangeOuter = ast::dynCast<ast::RangeExpr>(RangeAwaitVar->Bindings[0].Init);
        ASSERT_NE(RangeOuter, nullptr);
        EXPECT_TRUE(ast::isa<ast::AwaitExpr>(RangeOuter->End));

        // Verify quote replay of CodeKind.Stmt produces identical AST dump and valid PrePruneOrdinals.
        const auto StmtQuoteUnit = parseSource("const Q: i32 = quote[CodeKind.Stmt] {\n" + BodySource + "};");
        ASSERT_TRUE(StmtQuoteUnit.Succeeded);
        const auto* StmtQuote = ast::cast<ast::QuoteExpr>(ast::cast<ast::VarDecl>(StmtQuoteUnit.Root->Items[0])->Bindings[0].Init);
        ast::ASTContext StmtReplayContext;
        const ParsedCodeSlot StmtReplay = parseCodeSlot(Context, StmtReplayContext, ast::CodeSlotKind::Stmt, StmtQuote->Tokens, StmtQuoteUnit.Source, StmtQuote->getSourceRange());
        ASSERT_TRUE(StmtReplay.Succeeded);
        ASSERT_EQ(StmtReplay.Statements.size(), Fn->Body->Statements.size());
        for (std::size_t Index = 0; Index < StmtReplay.Statements.size(); ++Index)
        {
            EXPECT_EQ(ast::dumpStmt(*StmtReplay.Statements[Index]), ast::dumpStmt(*Fn->Body->Statements[Index]));
        }
        EXPECT_NE(ast::cast<ast::YieldStmt>(StmtReplay.Statements[0])->Keyword.PrePruneOrdinal, tokenizer::Token::InvalidPrePruneOrdinal);
        ASSERT_TRUE(ast::cast<ast::ForStmt>(StmtReplay.Statements[4])->Await.has_value());
        EXPECT_NE(ast::cast<ast::ForStmt>(StmtReplay.Statements[4])->Await->PrePruneOrdinal, tokenizer::Token::InvalidPrePruneOrdinal);

        // CodeKind.Expr quote slot parses 'await f()' without requiring enclosing async context.
        const auto ExprQuoteUnit = parseSource("const Q: i32 = quote[CodeKind.Expr] { await f() };");
        ASSERT_TRUE(ExprQuoteUnit.Succeeded);
        const auto* ExprQuote = ast::cast<ast::QuoteExpr>(ast::cast<ast::VarDecl>(ExprQuoteUnit.Root->Items[0])->Bindings[0].Init);
        ast::ASTContext ExprReplayContext;
        const ParsedCodeSlot ExprReplay = parseCodeSlot(Context, ExprReplayContext, ast::CodeSlotKind::Expr, ExprQuote->Tokens, ExprQuoteUnit.Source, ExprQuote->getSourceRange());
        ASSERT_TRUE(ExprReplay.Succeeded);
        EXPECT_EQ(ast::dumpExpr(*ExprReplay.Expression), "(Await (Call (Id f)))");
        EXPECT_NE(ast::cast<ast::AwaitExpr>(ExprReplay.Expression)->Keyword.PrePruneOrdinal, tokenizer::Token::InvalidPrePruneOrdinal);

        // Classic 'for await (;;)' and missing await operand are rejected at parse time.
        expectHasDiagnostic("func f() -> void { for await (;;) {} }", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("func f() -> void { _ = await ; }", DiagnosticKind::ParserExpectedToken);
    }
} // namespace ink::frontend::parser::test
