#include "parser_test_support.h"

namespace ink::frontend::parser::test
{
    // Local variable bindings support inferred types, discards, tuple destructuring with rest items, and reject single non-rest tuple bindings without a trailing comma.
    TEST_F(ParserTest, ParsesLocalBindingsAndTupleDestructuring)
    {
        const std::string Dump = dumpFuncBody("var a = 1, _: i32 = 2;\nconst () = unit();\nvar (x,) = one();\nconst (first, rest..., last): tuple[i32, i32] = tup();\nvar (..., tail) = seq();\nvar (onlyRest...) = seq();\n");
        EXPECT_EQ(Dump, "(Block (DeclStmt (VarDecl var (Bind a = (Int 1)) (Bind _ : (NamedType i32) = (Int 2)))) (DeclStmt (VarDecl const (Bind (TupleBinding) = (Call (Id unit))))) (DeclStmt (VarDecl var (Bind (TupleBinding x) = (Call (Id one))))) (DeclStmt (VarDecl const (Bind (TupleBinding first (Rest rest) last) : (NamedType tuple[(Id i32) (Id i32)]) = (Call (Id tup))))) (DeclStmt (VarDecl var (Bind (TupleBinding (Rest) tail) = (Call (Id seq))))) (DeclStmt (VarDecl var (Bind (TupleBinding (Rest onlyRest)) = (Call (Id seq))))))");
        expectHasDiagnostic("func f() -> void { var (a) = x; }", DiagnosticKind::ParserInvalidSyntax);
    }

    // Statement-start disambiguation cleanly separates attributed/bare FuncType expressions, comptime expressions/blocks/decls, local functions, and splice statements.
    TEST_F(ParserTest, DisambiguatesStatementStartConstructs)
    {
        const std::string Dump = dumpFuncBody("#[abi(\"C\")] func(i32) -> i32;\nfunc(i32) -> i32;\n#[inline] func localFn() -> void {}\ncomptime(1 + 2);\ncomptime { assert(true); }\ncomptime var C = 10;\n$(emitStmt());\n$(target) = 5;\n_ = ignored();\n");
        EXPECT_EQ(Dump, "(Block (ExprStmt (FuncTypeExpr (FuncType (Attr (Item (NamedType abi) (Args (Str \"C\")))) (Params ((NamedType i32))) -> (NamedType i32)))) (ExprStmt (FuncTypeExpr (FuncType (Params ((NamedType i32))) -> (NamedType i32)))) (DeclStmt (FuncDecl (Attr (Item (NamedType inline))) localFn (Params) -> (NamedType void) (Block))) (ExprStmt (Comptime (Bin + (Int 1) (Int 2)))) (ComptimeBlock (Block (ExprStmt (Call (Id assert) true)))) (DeclStmt (VarDecl comptime var (Bind C = (Int 10)))) (ExprStmt (Splice (Call (Id emitStmt)))) (Assign = (Splice (Id target)) (Int 5)) (Assign = (Discard) (Call (Id ignored))))");
    }

    // Control flow statements cover if/else, comptime if (with block/${}/$() and else if vs else comptime if), loops, labels, defer, return, break, continue, yield, and all assignment operators.
    TEST_F(ParserTest, ParsesControlFlowAndLabeledLoopStatements)
    {
        const std::string Source = "if (a) { return 1; } else if (b) { return; } else { yield 2; }\ncomptime if (A) ${ var x = 1; } else comptime if (B) $(gen()); else if (C) { x += 1; }\nouter: while (running) { break outer; }\ninner: do { continue inner; } while (more);\nlbl: for (var (k, v): Pair in (lambda() { return items; })()) { defer cleanup(k); defer { finish(v); } }\nfor (var i = 0; i < 10; i += 1, j <<= 1) {}\nfor (; ; ) {}\nct: comptime for (f in fields) ${ var $(f) = 0; }\n";
        const auto Unit = parseSource("func f() -> void {\n" + Source + "}");
        ASSERT_TRUE(Unit.Succeeded);
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        const auto* Fn = ast::cast<ast::FuncDecl>(Unit.Root->Items[0]);
        ASSERT_EQ(Fn->Body->Statements.size(), 8U);

        const auto* CtIf = ast::dynCast<ast::ComptimeIfStmt>(Fn->Body->Statements[1]);
        ASSERT_NE(CtIf, nullptr);
        EXPECT_EQ(CtIf->ThenBranch.Kind, ast::ComptimeStmtBranchKind::SpliceBlock);
        ASSERT_EQ(CtIf->ElseBranch.Kind, ast::ComptimeStmtElseKind::ComptimeIf);
        EXPECT_EQ(CtIf->ElseBranch.ComptimeIf->ThenBranch.Kind, ast::ComptimeStmtBranchKind::SpliceDecl);
        EXPECT_EQ(CtIf->ElseBranch.ComptimeIf->ElseBranch.Kind, ast::ComptimeStmtElseKind::RuntimeIf);

        // Verify balanced semicolon scanner did not mistake the ';' inside the lambda block for a classic for header.
        const auto* LabeledFor = ast::dynCast<ast::LabeledLoopStmt>(Fn->Body->Statements[4]);
        ASSERT_NE(LabeledFor, nullptr);
        const auto* ForInNode = ast::dynCast<ast::ForStmt>(LabeledFor->Loop);
        ASSERT_NE(ForInNode, nullptr);
        EXPECT_TRUE(ForInNode->Header.IsForIn);

        const auto* ClassicFor = ast::dynCast<ast::ForStmt>(Fn->Body->Statements[5]);
        ASSERT_NE(ClassicFor, nullptr);
        EXPECT_FALSE(ClassicFor->Header.IsForIn);
        EXPECT_NE(ClassicFor->Header.Classic.InitDecl, nullptr);
        EXPECT_NE(ClassicFor->Header.Classic.Condition, nullptr);
        EXPECT_EQ(ClassicFor->Header.Classic.StepStmts.size(), 2U);

        const auto* EmptyFor = ast::dynCast<ast::ForStmt>(Fn->Body->Statements[6]);
        ASSERT_NE(EmptyFor, nullptr);
        EXPECT_FALSE(EmptyFor->Header.IsForIn);
        EXPECT_EQ(EmptyFor->Header.Classic.InitDecl, nullptr);
        EXPECT_EQ(EmptyFor->Header.Classic.Condition, nullptr);
        EXPECT_TRUE(EmptyFor->Header.Classic.StepStmts.empty());

        const auto* LabeledComptimeFor = ast::dynCast<ast::LabeledLoopStmt>(Fn->Body->Statements[7]);
        ASSERT_NE(LabeledComptimeFor, nullptr);
        EXPECT_TRUE(ast::isa<ast::ComptimeForStmt>(LabeledComptimeFor->Loop));
    }

    // Match statements and comptime match statements parse all pattern forms including or-patterns, bindings, ranges, paths, arrays, tuples, LL(3) pack indices, and splice arms.
    TEST_F(ParserTest, ParsesMatchStatementsAndAllPatternForms)
    {
        const std::string Source = "match (val) {\n    0..10 | 20..=Max | ..0 | ..=-1 | 100.. => return 1;\n    Config.Min..=Config.Max | -Config.Limit | -42 | 'a' | \"hi\" | true | false | null => return 2;\n    _: ?i32 | c: Circle | var x | const $(dynName): i32 => { use(x); }\n    Option[i32].Some(const v) if (v > 0) => return v;\n    Point(x = 1, $(yField) = var y, ...) => return y;\n    Point(...) => return 3;\n    [first, var rest..., Ts...[0], $(Pack)...[1], $(sRest)...] => return 4;\n    () | (p) | (p,) | (rest...) | (..., last) => return 5;\n    $(genStmtArms());\n    _ => return 0;\n}\ncomptime match (T) {\n    TypeInfo.Int => ${ var a = 1; }\n    $(genCtArms());\n}\n";
        const auto Unit = parseSource("func f() -> i32 {\n" + Source + "}");
        ASSERT_TRUE(Unit.Succeeded);
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        const auto* Fn = ast::cast<ast::FuncDecl>(Unit.Root->Items[0]);
        ASSERT_EQ(Fn->Body->Statements.size(), 2U);

        const auto* MatchNode = ast::dynCast<ast::MatchStmt>(Fn->Body->Statements[0]);
        ASSERT_NE(MatchNode, nullptr);
        ASSERT_EQ(MatchNode->Arms.size(), 10U);
        EXPECT_TRUE(MatchNode->Arms[8].IsSplice);

        // Verify LL(3) distinction in array pattern: 'rest...' is a rest item while 'Ts...[0]' and '$(Pack)...[1]' are PathPatterns!
        const auto* ArrPat = ast::dynCast<ast::ArrayPattern>(MatchNode->Arms[6].Pat);
        ASSERT_NE(ArrPat, nullptr);
        ASSERT_EQ(ArrPat->Items.size(), 5U);
        EXPECT_FALSE(ArrPat->Items[0].IsRest);
        EXPECT_TRUE(ArrPat->Items[1].IsRest);
        EXPECT_FALSE(ArrPat->Items[2].IsRest);
        EXPECT_TRUE(ast::isa<ast::PathPattern>(ArrPat->Items[2].SubPattern));
        EXPECT_FALSE(ArrPat->Items[3].IsRest);
        EXPECT_TRUE(ast::isa<ast::PathPattern>(ArrPat->Items[3].SubPattern));
        EXPECT_TRUE(ArrPat->Items[4].IsRest);

        // Verify ParenOrTuplePattern distinguishes '()', '(p)', '(p,)', '(rest...)', and '(..., last)'.
        const auto* TupleOrPat = ast::dynCast<ast::OrPattern>(MatchNode->Arms[7].Pat);
        ASSERT_NE(TupleOrPat, nullptr);
        ASSERT_EQ(TupleOrPat->Alternatives.size(), 5U);
        EXPECT_TRUE(ast::isa<ast::TuplePattern>(TupleOrPat->Alternatives[0]));
        EXPECT_TRUE(ast::isa<ast::ParenPattern>(TupleOrPat->Alternatives[1]));
        EXPECT_TRUE(ast::isa<ast::TuplePattern>(TupleOrPat->Alternatives[2]));
        EXPECT_TRUE(ast::isa<ast::TuplePattern>(TupleOrPat->Alternatives[3]));
        EXPECT_TRUE(ast::isa<ast::TuplePattern>(TupleOrPat->Alternatives[4]));

        const auto* CtMatch = ast::dynCast<ast::ComptimeMatchStmt>(Fn->Body->Statements[1]);
        ASSERT_NE(CtMatch, nullptr);
        ASSERT_EQ(CtMatch->Arms.size(), 2U);
        EXPECT_TRUE(ast::isa<ast::SpliceBlockStmt>(CtMatch->Arms[0].Body));
        EXPECT_TRUE(CtMatch->Arms[1].IsSplice);
    }

    // Bare '..' is rejected as a pattern because wildcard matching uses '_'.
    TEST_F(ParserTest, RejectsBareDotDotPattern)
    {
        expectHasDiagnostic("func f() -> void { match (x) { .. => return; } }", DiagnosticKind::ParserExpectedToken);
    }
} // namespace ink::frontend::parser::test
