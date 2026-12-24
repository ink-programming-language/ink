#include "parser_test_support.h"

namespace ink::frontend::parser::test
{
    // Every assignment token selects its own AST operator and retains exactly its source bytes in direct and replayed statements.
    TEST_F(ParserTest, PreservesAssignmentOperatorsAndSpansInDirectAndReplay)
    {
        struct Assignment
        {
                const char* Spelling;
                ast::AssignOpKind Op;
        };
        constexpr Assignment Cases[] = {
            {"=", ast::AssignOpKind::Assign},
            {"+=", ast::AssignOpKind::PlusAssign},
            {"-=", ast::AssignOpKind::MinusAssign},
            {"*=", ast::AssignOpKind::StarAssign},
            {"/=", ast::AssignOpKind::SlashAssign},
            {"%=", ast::AssignOpKind::PercentAssign},
            {"&=", ast::AssignOpKind::AmpAssign},
            {"|=", ast::AssignOpKind::PipeAssign},
            {"^=", ast::AssignOpKind::CaretAssign},
            {"<<=", ast::AssignOpKind::ShiftLeftAssign},
            {">>=", ast::AssignOpKind::ShiftRightAssign},
        };
        for (const auto& [Spelling, Op] : Cases)
        {
            const std::string Body = std::string("x ") + Spelling + " 1;";
            SCOPED_TRACE(Body);
            const auto checkAssignment = [&](const ParsedUnit& Unit, std::span<const ast::Stmt* const> Statements)
            {
                ASSERT_EQ(Statements.size(), 1U);
                const auto* Assign = ast::dynCast<ast::AssignStmt>(Statements.front());
                ASSERT_NE(Assign, nullptr);
                EXPECT_EQ(Assign->Op, Op);
                ASSERT_NE(Unit.SourceBuffer, nullptr);
                const auto& Text = Unit.SourceBuffer->text();
                EXPECT_EQ(core::sourceTextInRange(Text, Assign->OpSpan), Spelling);
                EXPECT_EQ(core::sourceTextInRange(Text, Assign->getSourceRange()), Body);
                EXPECT_EQ(ast::dumpStmt(*Assign), std::string("(Assign ") + Spelling + " (Id x) (Int 1))");
            };
            const auto Unit = parseSource("func f() -> void { " + Body + " }");
            ASSERT_TRUE(Unit.Succeeded);
            ASSERT_NE(Unit.Root, nullptr);
            ASSERT_EQ(Unit.Root->Items.size(), 1U);
            const auto* Func = ast::dynCast<ast::FuncDecl>(Unit.Root->Items.front());
            ASSERT_NE(Func, nullptr);
            ASSERT_NE(Func->Body, nullptr);
            checkAssignment(Unit, Func->Body->Statements);
            const auto [Quoted, Slot] = replayQuoteBody(ast::CodeSlotKind::Stmt, Body);
            ASSERT_TRUE(Slot.Succeeded);
            checkAssignment(Quoted, Slot.Statements);
        }
    }

    // Local variable bindings support inferred types, discards, tuple destructuring with DynamicIdent rest items, and reject single non-rest tuple bindings, discard without initializer, '$(x)...' rest items, and inline per-element type annotations.
    TEST_F(ParserTest, ParsesLocalBindingsAndTupleDestructuring)
    {
        const std::string Dump = dumpFuncBody("var a = 1, _: i32 = 2;\nconst () = unit();\nvar (x,) = one();\nconst (first, rest..., $#(dynRest)..., last): tuple[i32, i32] = tup();\nvar (..., tail) = seq();\nvar (onlyRest...) = seq();\nfor ((a, b): tuple[i32, u8] in [(1, 2), (3, 4)]) { _ = (a, b); }\n");
        EXPECT_EQ(Dump, "(Block (DeclStmt (VarDecl var (Bind a = (Int 1)) (Bind _ : (NamedType i32) = (Int 2)))) (DeclStmt (VarDecl const (Bind (TupleBinding) = (Call (Id unit))))) (DeclStmt (VarDecl var (Bind (TupleBinding x) = (Call (Id one))))) (DeclStmt (VarDecl const (Bind (TupleBinding first (Rest rest) (Rest (DynIdent (Id dynRest))) last) : (NamedType tuple[(Id i32) (Id i32)]) = (Call (Id tup))))) (DeclStmt (VarDecl var (Bind (TupleBinding (Rest) tail) = (Call (Id seq))))) (DeclStmt (VarDecl var (Bind (TupleBinding (Rest onlyRest)) = (Call (Id seq))))) (For (ForIn (TupleBinding a b) : (NamedType tuple[(Id i32) (Id u8)]) in (Array (Tuple (Int 1) (Int 2)) (Tuple (Int 3) (Int 4)))) (Block (Assign = (Discard) (Tuple (Id a) (Id b))))))");
        expectHasDiagnostic("func f() -> void { var (a) = x; }", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("func f() -> void { var _: i32; }", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("func f() -> void { var ($(bad)...) = x; }", DiagnosticKind::ParserExpectedToken);

        // Inline per-element type annotations inside TupleBinding are rejected cleanly without cascading errors into the outer binding or for-in header.
        const auto ForInInline = parseSource("func f() -> void { for ((a: i32, b: u8) in [(1, 2), (3, 4)]) { _ = (a, b); } }");
        EXPECT_FALSE(ForInInline.Succeeded);
        ASSERT_EQ(Diagnostics.diagnostics().size(), 2U);
        EXPECT_EQ(Diagnostics.diagnostics()[0].Kind, DiagnosticKind::ParserInvalidSyntax);
        EXPECT_EQ(Diagnostics.diagnostics()[1].Kind, DiagnosticKind::ParserInvalidSyntax);

        const auto VarInline = parseSource("func f() -> void { var (a: i32, rest...: tuple[u8]) = (1, 2); }");
        EXPECT_FALSE(VarInline.Succeeded);
        ASSERT_EQ(Diagnostics.diagnostics().size(), 2U);
        EXPECT_EQ(Diagnostics.diagnostics()[0].Kind, DiagnosticKind::ParserInvalidSyntax);
        EXPECT_EQ(Diagnostics.diagnostics()[1].Kind, DiagnosticKind::ParserInvalidSyntax);
    }

    // Bare and attributed func_ptr type expressions can start statements but cannot introduce named functions.
    TEST_F(ParserTest, DistinguishesFuncPtrExpressionsFromFunctionDeclarations)
    {
        EXPECT_EQ(dumpFuncBody("func_ptr() -> void; #[abi(\"C\")] func_ptr() -> void; func local() -> void {}"), "(Block (ExprStmt (FuncTypeExpr (FuncType func_ptr (Params) -> (NamedType void)))) (ExprStmt (FuncTypeExpr (FuncType (Attr (Item (MetaPath abi) (Args (Str \"C\")))) func_ptr (Params) -> (NamedType void)))) (DeclStmt (FuncDecl local (Params) -> (NamedType void) (Block))))");
        expectHasDiagnostic("func_ptr named() -> void;", DiagnosticKind::ParserUnexpectedToken);
        expectHasDiagnostic("func outer() -> void { func_ptr named() -> void; }", DiagnosticKind::ParserExpectedToken);
    }

    // Statement-start disambiguation cleanly separates attributed FuncType expressions, attributed comptime blocks, local functions, splice pack statements '$(xs)...;', pack-indexed splice statements '$(xs)...[0] = 1;', and ordinary splice statements.
    TEST_F(ParserTest, DisambiguatesStatementStartConstructsAndSplicePackStmts)
    {
        const std::string Dump = dumpFuncBody("#[abi(\"C\")] func(i32) -> i32;\nfunc(i32) -> i32;\n#[inline] func localFn() -> void {}\ncomptime(1 + 2);\n#[allow(unused)] comptime { assert(true); }\ncomptime var C = 10;\n$(emitStmt());\n$(emitMany)...;\n$(xs)...[0] = 1;\n$(target) = 5;\n_ = ignored();\n");
        EXPECT_EQ(Dump, "(Block (ExprStmt (FuncTypeExpr (FuncType (Attr (Item (MetaPath abi) (Args (Str \"C\")))) (Params ((NamedType i32))) -> (NamedType i32)))) (ExprStmt (FuncTypeExpr (FuncType (Params ((NamedType i32))) -> (NamedType i32)))) (DeclStmt (FuncDecl (Attr (Item (MetaPath inline))) localFn (Params) -> (NamedType void) (Block))) (ExprStmt (Comptime (Bin + (Int 1) (Int 2)))) (ComptimeBlock (Attr (Item (MetaPath allow) (Args (Id unused)))) (Block (ExprStmt (Call (Id assert) true)))) (DeclStmt (VarDecl comptime var (Bind C = (Int 10)))) (ExprStmt (Splice (Call (Id emitStmt)))) (SplicePackStmt (Splice (Id emitMany))) (Assign = (PackIndex (Splice (Id xs)) (Int 0)) (Int 1)) (Assign = (Splice (Id target)) (Int 5)) (Assign = (Discard) (Call (Id ignored))))");

        const auto Unit = parseSource("func f() -> void { $(emitMany)...; }");
        ASSERT_TRUE(Unit.Succeeded);
        const auto* Fn = ast::cast<ast::FuncDecl>(Unit.Root->Items[0]);
        const auto* PackStmt = ast::dynCast<ast::SplicePackStmt>(Fn->Body->Statements[0]);
        ASSERT_NE(PackStmt, nullptr);
        EXPECT_NE(PackStmt->EllipsisTokenOrdinal, tokenizer::Token::InvalidPrePruneOrdinal);
    }

    // IfStmt and SwitchStmt support InitExprHeader (with VarDecl or SimpleStmtList), elif chains, labeled switches, and reject empty ';' initializers and deprecated 'else if' / 'else comptime if'.
    TEST_F(ParserTest, ParsesIfElifSwitchAndInitExprHeaders)
    {
        const std::string Source = "if (var x = get(); x > 0) { return x; } elif (y = next(), z += 1; y < z) { return y; } else { return 0; }\ncomptime if (A) ${ var a = 1; } elif (B) $(gen()); else { a += 1; }\nsw: switch (var tag = kind(); tag) {\n    case 1, 2,: { break sw; }\n    case 3: { return 3; }\n    default: { return 0; }\n}\n";
        const auto Unit = parseSource("func f() -> i32 {\n" + Source + "}");
        ASSERT_TRUE(Unit.Succeeded);
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        const auto* Fn = ast::cast<ast::FuncDecl>(Unit.Root->Items[0]);
        ASSERT_EQ(Fn->Body->Statements.size(), 3U);

        const auto* IfNode = ast::dynCast<ast::IfStmt>(Fn->Body->Statements[0]);
        ASSERT_NE(IfNode, nullptr);
        EXPECT_NE(IfNode->Header.Init.decl(), nullptr);
        ASSERT_EQ(IfNode->ElifBranches.size(), 1U);
        EXPECT_EQ(IfNode->ElifBranches[0].Header.Init.stmts().size(), 2U);
        EXPECT_NE(IfNode->ElseBlock, nullptr);

        const auto* CtIf = ast::dynCast<ast::ComptimeIfStmt>(Fn->Body->Statements[1]);
        ASSERT_NE(CtIf, nullptr);
        EXPECT_NE(CtIf->ThenBranch.spliceBlock(), nullptr);
        ASSERT_EQ(CtIf->ElifBranches.size(), 1U);
        EXPECT_NE(CtIf->ElifBranches[0].Branch.spliceDecl(), nullptr);
        EXPECT_TRUE(CtIf->ElseBranch.has_value());

        const auto* LabeledSwitch = ast::dynCast<ast::LabeledStmt>(Fn->Body->Statements[2]);
        ASSERT_NE(LabeledSwitch, nullptr);
        const auto* SwitchNode = ast::dynCast<ast::SwitchStmt>(LabeledSwitch->Body);
        ASSERT_NE(SwitchNode, nullptr);
        EXPECT_NE(SwitchNode->Header.Init.decl(), nullptr);
        ASSERT_EQ(SwitchNode->Arms.size(), 3U);
        EXPECT_FALSE(SwitchNode->Arms[0].IsDefault);
        EXPECT_EQ(SwitchNode->Arms[0].CaseItems.size(), 2U);
        EXPECT_TRUE(SwitchNode->Arms[2].IsDefault);

        // Verify empty ';' in InitExprHeader and deprecated 'else if' / 'else comptime if' are rejected.
        expectHasDiagnostic("func f() -> void { if (; x) {} }", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("func f() -> void { switch (; x) {} }", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("func f() -> void { if (a) {} else if (b) {} }", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("func f() -> void { comptime if (a) {} else comptime if (b) {} }", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("func f() -> void { comptime if (a) {} else if (b) {} }", DiagnosticKind::ParserInvalidSyntax);
    }

    // Loops, labeled statements (including DynamicIdent labels), lambda-containing for-in iterables, classic for headers, reference bindings, defer, and comptime break/continue parse cleanly.
    TEST_F(ParserTest, ParsesLoopsLabelsReferenceBindingsAndComptimeControlFlow)
    {
        const std::string Source = "outer: while (running) { break outer; }\n$#(dynLbl): do { continue $#(dynLbl); } while (more);\nlbl: for (var (k, v): Pair in (lambda() { return items; })()) { defer cleanup(k); defer { finish(v); } }\nfor (&x in a) {}\nfor (&const y in b) {}\nfor (var i = 0; i < 10; i += 1, j <<= 1) {}\nfor (; ; ) {}\nct: comptime for (&const rx in fields) {\n    comptime if (i == 1) { comptime continue ct; }\n    comptime if (i == 2) { comptime break; }\n}\n";
        const auto Unit = parseSource("func f() -> void {\n" + Source + "}");
        ASSERT_TRUE(Unit.Succeeded);
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        const auto* Fn = ast::cast<ast::FuncDecl>(Unit.Root->Items[0]);
        ASSERT_EQ(Fn->Body->Statements.size(), 8U);

        const auto* DynLabeled = ast::dynCast<ast::LabeledStmt>(Fn->Body->Statements[1]);
        ASSERT_NE(DynLabeled, nullptr);
        EXPECT_EQ(DynLabeled->Label.kind(), ast::DeclNameKind::DynamicIdent);

        // Balanced semicolon scanner must not mistake the ';' inside the lambda block for a classic for header.
        const auto* LabeledFor = ast::dynCast<ast::LabeledStmt>(Fn->Body->Statements[2]);
        ASSERT_NE(LabeledFor, nullptr);
        const auto* ForInNode = ast::dynCast<ast::ForStmt>(LabeledFor->Body);
        ASSERT_NE(ForInNode, nullptr);
        EXPECT_TRUE(ForInNode->Header.isForIn());
        EXPECT_FALSE(ForInNode->Await.has_value());

        const auto* RefFor = ast::cast<ast::ForStmt>(Fn->Body->Statements[3]);
        ASSERT_NE(RefFor->Header.forIn(), nullptr);
        EXPECT_EQ(RefFor->Header.forIn()->BindingMode, ast::ForInBindingMode::Ref);
        const auto* ConstRefFor = ast::cast<ast::ForStmt>(Fn->Body->Statements[4]);
        ASSERT_NE(ConstRefFor->Header.forIn(), nullptr);
        EXPECT_EQ(ConstRefFor->Header.forIn()->BindingMode, ast::ForInBindingMode::ConstRef);

        const auto* ClassicFor = ast::cast<ast::ForStmt>(Fn->Body->Statements[5]);
        EXPECT_FALSE(ClassicFor->Header.isForIn());
        ASSERT_NE(ClassicFor->Header.classic(), nullptr);
        EXPECT_NE(ClassicFor->Header.classic()->Init.decl(), nullptr);
        EXPECT_NE(ClassicFor->Header.classic()->Condition, nullptr);
        EXPECT_EQ(ClassicFor->Header.classic()->StepStmts.size(), 2U);

        const auto* EmptyFor = ast::cast<ast::ForStmt>(Fn->Body->Statements[6]);
        EXPECT_FALSE(EmptyFor->Header.isForIn());
        ASSERT_NE(EmptyFor->Header.classic(), nullptr);
        EXPECT_EQ(EmptyFor->Header.classic()->Init.decl(), nullptr);
        EXPECT_EQ(EmptyFor->Header.classic()->Condition, nullptr);
        EXPECT_TRUE(EmptyFor->Header.classic()->StepStmts.empty());

        const auto* LabeledCtFor = ast::cast<ast::LabeledStmt>(Fn->Body->Statements[7]);
        const auto* CtFor = ast::cast<ast::ComptimeForStmt>(LabeledCtFor->Body);
        EXPECT_NE(CtFor->ForTokenOrdinal, tokenizer::Token::InvalidPrePruneOrdinal);
        ASSERT_NE(CtFor->Header.forIn(), nullptr);
        EXPECT_EQ(CtFor->Header.forIn()->BindingMode, ast::ForInBindingMode::ConstRef);

        // Reject invalid reference destructuring, splice label, and defer comptime break.
        expectHasDiagnostic("func f() -> void { for (&(x, y) in xs) {} }", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("func f() -> void { $(bad): while (true) {} }", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("func f() -> void { defer comptime break; }", DiagnosticKind::ParserExpectedToken);
    }
} // namespace ink::frontend::parser::test
