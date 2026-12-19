#include "parser_test_support.h"

namespace ink::frontend::parser::test
{
    // Local variable bindings support inferred types, discards, tuple destructuring with rest items, and reject single non-rest tuple bindings without a trailing comma as well as inline per-element type annotations.
    TEST_F(ParserTest, ParsesLocalBindingsAndTupleDestructuring)
    {
        const std::string Dump = dumpFuncBody("var a = 1, _: i32 = 2;\nconst () = unit();\nvar (x,) = one();\nconst (first, rest..., last): tuple[i32, i32] = tup();\nvar (..., tail) = seq();\nvar (onlyRest...) = seq();\nfor ((a, b): tuple[i32, u8] in [(1, 2), (3, 4)]) { _ = (a, b); }\n");
        EXPECT_EQ(Dump, "(Block (DeclStmt (VarDecl var (Bind a = (Int 1)) (Bind _ : (NamedType i32) = (Int 2)))) (DeclStmt (VarDecl const (Bind (TupleBinding) = (Call (Id unit))))) (DeclStmt (VarDecl var (Bind (TupleBinding x) = (Call (Id one))))) (DeclStmt (VarDecl const (Bind (TupleBinding first (Rest rest) last) : (NamedType tuple[(Id i32) (Id i32)]) = (Call (Id tup))))) (DeclStmt (VarDecl var (Bind (TupleBinding (Rest) tail) = (Call (Id seq))))) (DeclStmt (VarDecl var (Bind (TupleBinding (Rest onlyRest)) = (Call (Id seq))))) (For (ForIn (TupleBinding a b) : (NamedType tuple[(Id i32) (Id u8)]) in (Array (Tuple (Int 1) (Int 2)) (Tuple (Int 3) (Int 4)))) (Block (Assign = (Discard) (Tuple (Id a) (Id b))))))");
        expectHasDiagnostic("func f() -> void { var (a) = x; }", DiagnosticKind::ParserInvalidSyntax);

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
        EXPECT_EQ(dumpFuncBody("func_ptr() -> void; #[abi(\"C\")] func_ptr() -> void; func local() -> void {}"), "(Block (ExprStmt (FuncTypeExpr (FuncType func_ptr (Params) -> (NamedType void)))) (ExprStmt (FuncTypeExpr (FuncType (Attr (Item (NamedType abi) (Args (Str \"C\")))) func_ptr (Params) -> (NamedType void)))) (DeclStmt (FuncDecl local (Params) -> (NamedType void) (Block))))");
        expectHasDiagnostic("const invalid: unsafe func_ptr() -> void;", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("func_ptr named() -> void;", DiagnosticKind::ParserUnexpectedToken);
        expectHasDiagnostic("func outer() -> void { func_ptr named() -> void; }", DiagnosticKind::ParserExpectedToken);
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
        const std::string Source = "match (val) {\n    0..10 | 20..=Max | ..0 | ..=-1 | 100.. => return 1;\n    Config.Min..=Config.Max | -Config.Limit | -42 | 'a' | \"hi\" | true | false | nullptr => return 2;\n    _: *i32 | c: Circle | var x | const $(dynName): i32 => { use(x); }\n    Option[i32].Some(const v) if (v > 0) => return v;\n    Point(x = 1, $(yField) = var y, ...) => return y;\n    Point(...) => return 3;\n    [first, var rest..., Ts...[0], $(Pack)...[1], $(sRest)...] => return 4;\n    () | (p) | (p,) | (rest...) | (..., last) => return 5;\n    $(genStmtArms());\n    _ => return 0;\n}\ncomptime match (T) {\n    TypeInfo.Int => ${ var a = 1; }\n    $(genCtArms());\n}\n";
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
        EXPECT_EQ(CtMatch->Arms[0].BodyKind, ast::ComptimeMatchStmtBodyKind::SpliceBlock);
        EXPECT_TRUE(ast::isa<ast::SpliceBlockStmt>(CtMatch->Arms[0].Body));
        EXPECT_TRUE(CtMatch->Arms[1].IsSplice);
    }

    // ComptimeMatchStmtArm disambiguates standalone '$(Expr);' splice bodies as SpliceDecl while preserving splice-led calls, assignments, binary expressions, splice blocks, ordinary non-decl statements, and missing-semicolon recovery.
    TEST_F(ParserTest, ComptimeMatchStmtArmDistinguishesSpliceDeclFromSpliceStatements)
    {
        const std::string Source = "comptime match (T) {\n    TypeInfo.Int => ${ var a = 1; }\n    TypeInfo.Float => $(genStmts());\n    $(dynPat) => $(genForDyn());\n    TypeInfo.Bool => $(getFn())();\n    TypeInfo.Char => $(getTarget()).field = 1;\n    TypeInfo.String => $(lhs) + $(rhs);\n    $(genCtArms());\n    _ => return 0;\n}\nmatch (x) {\n    1 => $(runtimeExpr);\n}\n";
        const auto Unit = parseSource("func f() -> i32 {\n" + Source + "}");
        ASSERT_TRUE(Unit.Succeeded);
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        const auto* Fn = ast::cast<ast::FuncDecl>(Unit.Root->Items[0]);
        ASSERT_EQ(Fn->Body->Statements.size(), 2U);

        const auto* CtMatch = ast::dynCast<ast::ComptimeMatchStmt>(Fn->Body->Statements[0]);
        ASSERT_NE(CtMatch, nullptr);
        ASSERT_EQ(CtMatch->Arms.size(), 8U);

        EXPECT_EQ(CtMatch->Arms[0].BodyKind, ast::ComptimeMatchStmtBodyKind::SpliceBlock);
        EXPECT_TRUE(ast::isa<ast::SpliceBlockStmt>(CtMatch->Arms[0].Body));
        EXPECT_EQ(CtMatch->Arms[0].BodySplice, nullptr);

        EXPECT_EQ(CtMatch->Arms[1].BodyKind, ast::ComptimeMatchStmtBodyKind::SpliceDecl);
        EXPECT_EQ(CtMatch->Arms[1].Body, nullptr);
        ASSERT_NE(CtMatch->Arms[1].BodySplice, nullptr);
        EXPECT_EQ(CtMatch->Arms[1].BodySplice->Slot, ast::DeclSlotKind::Local);

        EXPECT_EQ(CtMatch->Arms[2].BodyKind, ast::ComptimeMatchStmtBodyKind::SpliceDecl);
        EXPECT_EQ(CtMatch->Arms[2].Body, nullptr);
        ASSERT_NE(CtMatch->Arms[2].BodySplice, nullptr);

        EXPECT_EQ(CtMatch->Arms[3].BodyKind, ast::ComptimeMatchStmtBodyKind::Stmt);
        EXPECT_EQ(CtMatch->Arms[3].BodySplice, nullptr);
        const auto* CallStmt = ast::dynCast<ast::ExprStmt>(CtMatch->Arms[3].Body);
        ASSERT_NE(CallStmt, nullptr);
        EXPECT_TRUE(ast::isa<ast::CallExpr>(CallStmt->Expression));

        EXPECT_EQ(CtMatch->Arms[4].BodyKind, ast::ComptimeMatchStmtBodyKind::Stmt);
        EXPECT_EQ(CtMatch->Arms[4].BodySplice, nullptr);
        EXPECT_TRUE(ast::isa<ast::AssignStmt>(CtMatch->Arms[4].Body));

        EXPECT_EQ(CtMatch->Arms[5].BodyKind, ast::ComptimeMatchStmtBodyKind::Stmt);
        EXPECT_EQ(CtMatch->Arms[5].BodySplice, nullptr);
        const auto* AddStmt = ast::dynCast<ast::ExprStmt>(CtMatch->Arms[5].Body);
        ASSERT_NE(AddStmt, nullptr);
        EXPECT_TRUE(ast::isa<ast::BinaryExpr>(AddStmt->Expression));

        EXPECT_TRUE(CtMatch->Arms[6].IsSplice);
        ASSERT_NE(CtMatch->Arms[6].Splice, nullptr);

        EXPECT_EQ(CtMatch->Arms[7].BodyKind, ast::ComptimeMatchStmtBodyKind::Stmt);
        EXPECT_TRUE(ast::isa<ast::ReturnStmt>(CtMatch->Arms[7].Body));

        EXPECT_EQ(ast::dumpStmt(*CtMatch), "(ComptimeMatchStmt (Id T) (Arm (PathPat (NamedType TypeInfo Int)) => (SpliceBlock (DeclStmt (VarDecl var (Bind a = (Int 1)))))) (Arm (PathPat (NamedType TypeInfo Float)) => (SpliceDecl (Splice (Call (Id genStmts))))) (Arm (PathPat (NamedType (Splice (Id dynPat)))) => (SpliceDecl (Splice (Call (Id genForDyn))))) (Arm (PathPat (NamedType TypeInfo Bool)) => (ExprStmt (Call (Splice (Call (Id getFn)))))) (Arm (PathPat (NamedType TypeInfo Char)) => (Assign = (Member (Splice (Call (Id getTarget))) field) (Int 1))) (Arm (PathPat (NamedType TypeInfo String)) => (ExprStmt (Bin + (Splice (Id lhs)) (Splice (Id rhs))))) (SpliceDecl (Splice (Call (Id genCtArms)))) (Arm (Wildcard) => (Return (Int 0))))");

        // Runtime match arm still parses standalone '$(expr);' as ExprStmt(SpliceExpr) rather than SpliceDecl.
        const auto* RuntimeMatch = ast::dynCast<ast::MatchStmt>(Fn->Body->Statements[1]);
        ASSERT_NE(RuntimeMatch, nullptr);
        ASSERT_EQ(RuntimeMatch->Arms.size(), 1U);
        const auto* RuntimeBody = ast::dynCast<ast::ExprStmt>(RuntimeMatch->Arms[0].Body);
        ASSERT_NE(RuntimeBody, nullptr);
        EXPECT_TRUE(ast::isa<ast::SpliceExpr>(RuntimeBody->Expression));

        expectHasDiagnostic("func f() -> void { comptime match (T) { 1 => $(missingSemi) _ => return; } }", DiagnosticKind::ParserExpectedToken);
    }

    // Bare '..' is rejected as a pattern because wildcard matching uses '_'.
    TEST_F(ParserTest, RejectsBareDotDotPattern)
    {
        expectHasDiagnostic("func f() -> void { match (x) { .. => return; } }", DiagnosticKind::ParserExpectedToken);
    }

    // Bare match and comptime match arms reject defer and comptime if/for/match statements without cascading errors into subsequent arms, while accepting block-wrapped, splice-block-wrapped, and parenthesized ComptimeIfExpr forms.
    TEST_F(ParserTest, RejectsBlockScopedStatementsInBareMatchArms)
    {
        expectHasDiagnostic("func f() -> void { match (x) { 1 => defer close(f); _ => {} } }", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("func f() -> void { match (x) { 1 => comptime if (C) ${ var a = 1; defer close(f); } _ => {} } }", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("func f() -> void { match (x) { 1 => comptime if (C) { foo(); } _ => {} } }", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("func f() -> void { match (x) { 1 => comptime for (i in 0..3) ${ var a = i; } _ => {} } }", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("func f() -> void { match (x) { 1 => lbl: comptime for (i in 0..3) { foo(i); } _ => {} } }", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("func f() -> void { match (x) { 1 => comptime match (K) { 0 => ${ var a = 1; } _ => {} } _ => {} } }", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("func f() -> void { comptime match (T) { 1 => defer close(f); _ => {} } }", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("func f() -> void { comptime match (T) { 1 => comptime if (C) ${ var a = 1; } _ => {} } }", DiagnosticKind::ParserInvalidSyntax);

        // Verify clean single-diagnostic recovery when a disallowed comptime if arm is followed by another arm.
        const auto RecoveryUnit = parseSource("func f() -> i32 { match (x) { 1 => comptime if (C) ${ var a = 1; defer close(f); } _ => return 0; } }");
        EXPECT_FALSE(RecoveryUnit.Succeeded);
        ASSERT_EQ(Diagnostics.diagnostics().size(), 1U);
        EXPECT_EQ(Diagnostics.diagnostics()[0].Kind, DiagnosticKind::ParserInvalidSyntax);
        const auto* RecoveryFn = ast::dynCast<ast::FuncDecl>(RecoveryUnit.Root->Items[0]);
        ASSERT_NE(RecoveryFn, nullptr);
        const auto* RecoveryMatch = ast::dynCast<ast::MatchStmt>(RecoveryFn->Body->Statements[0]);
        ASSERT_NE(RecoveryMatch, nullptr);
        ASSERT_EQ(RecoveryMatch->Arms.size(), 2U);
        EXPECT_TRUE(ast::isa<ast::ErrorStmt>(RecoveryMatch->Arms[0].Body));
        EXPECT_TRUE(ast::isa<ast::ReturnStmt>(RecoveryMatch->Arms[1].Body));

        const auto Unit = parseSource("func f() -> void {\n    match (x) {\n        1 => { comptime if (C) ${ var a = 1; defer close(f); } }\n        2 => (comptime if (C) foo() else bar());\n        3 => outer: while (running) { break outer; }\n        _ => comptime { check(); }\n    }\n    comptime match (T) {\n        1 => ${ comptime if (C) ${ var a = 1; defer close(f); } }\n        _ => { defer close(f); }\n    }\n}\n");
        ASSERT_TRUE(Unit.Succeeded);
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
    }

    // PathPattern parses empty zero-arity payload lists, anonymous/named rest bindings at head/middle/tail, spliced rest names, and LL(3) pack index disambiguation.
    TEST_F(ParserTest, ParsesPathPatternEmptyArgsAndNamedRestBindings)
    {
        const std::string Source = "match (cmd) {\n    Command.Invoke() => return 0;\n    Command.Invoke(...) => return 1;\n    Command.Invoke(const args...) => return 2;\n    Command.Invoke(var args...,) => return 3;\n    Command.Invoke(args...) => return 4;\n    Command.Invoke(const $(dynRest)...) => return 5;\n    Command.Invoke($(dynRest)...) => return 6;\n    Event(const first, const mid..., const last) => return 7;\n    Event(..., const tail) => return 8;\n    Cmd(Ts...[0], $(Pack)...[1], x = 1, $(y) = var v, ...) => return 9;\n}\n";
        const auto Unit = parseSource("func f() -> i32 {\n" + Source + "}");
        ASSERT_TRUE(Unit.Succeeded);
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        const auto* Fn = ast::cast<ast::FuncDecl>(Unit.Root->Items[0]);
        ASSERT_EQ(Fn->Body->Statements.size(), 1U);
        const auto* MatchNode = ast::dynCast<ast::MatchStmt>(Fn->Body->Statements[0]);
        ASSERT_NE(MatchNode, nullptr);
        ASSERT_EQ(MatchNode->Arms.size(), 10U);

        // 0: Command.Invoke() -> HasArgs=true, empty Args
        const auto* EmptyPat = ast::dynCast<ast::PathPattern>(MatchNode->Arms[0].Pat);
        ASSERT_NE(EmptyPat, nullptr);
        EXPECT_TRUE(EmptyPat->HasArgs);
        EXPECT_TRUE(EmptyPat->Args.Args.empty());
        EXPECT_EQ(ast::dumpPattern(*EmptyPat), "(PathPat (NamedType Command Invoke) (Args))");

        // 1: Command.Invoke(...) -> anonymous rest
        const auto* AnonRestPat = ast::dynCast<ast::PathPattern>(MatchNode->Arms[1].Pat);
        ASSERT_NE(AnonRestPat, nullptr);
        ASSERT_EQ(AnonRestPat->Args.Args.size(), 1U);
        EXPECT_TRUE(AnonRestPat->Args.Args[0].IsRest);
        EXPECT_FALSE(AnonRestPat->Args.Args[0].HasRestName);
        EXPECT_EQ(ast::dumpPattern(*AnonRestPat), "(PathPat (NamedType Command Invoke) (Args (Rest)))");

        // 2-4: const args..., var args..., unmarked args...
        const auto* ConstRestPat = ast::dynCast<ast::PathPattern>(MatchNode->Arms[2].Pat);
        ASSERT_NE(ConstRestPat, nullptr);
        ASSERT_EQ(ConstRestPat->Args.Args.size(), 1U);
        EXPECT_TRUE(ConstRestPat->Args.Args[0].IsRest);
        EXPECT_TRUE(ConstRestPat->Args.Args[0].HasMutability);
        EXPECT_EQ(ConstRestPat->Args.Args[0].Mutability, ast::MutabilityKind::Const);
        EXPECT_TRUE(ConstRestPat->Args.Args[0].HasRestName);
        EXPECT_EQ(ast::dumpPattern(*ConstRestPat), "(PathPat (NamedType Command Invoke) (Args (Rest const args)))");

        const auto* VarRestPat = ast::dynCast<ast::PathPattern>(MatchNode->Arms[3].Pat);
        ASSERT_NE(VarRestPat, nullptr);
        EXPECT_EQ(ast::dumpPattern(*VarRestPat), "(PathPat (NamedType Command Invoke) (Args (Rest var args)))");

        const auto* UnmarkedRestPat = ast::dynCast<ast::PathPattern>(MatchNode->Arms[4].Pat);
        ASSERT_NE(UnmarkedRestPat, nullptr);
        ASSERT_EQ(UnmarkedRestPat->Args.Args.size(), 1U);
        EXPECT_TRUE(UnmarkedRestPat->Args.Args[0].IsRest);
        EXPECT_FALSE(UnmarkedRestPat->Args.Args[0].HasMutability);
        EXPECT_TRUE(UnmarkedRestPat->Args.Args[0].HasRestName);
        EXPECT_EQ(ast::dumpPattern(*UnmarkedRestPat), "(PathPat (NamedType Command Invoke) (Args (Rest args)))");

        // 5-6: spliced rest names with and without explicit mutability
        EXPECT_EQ(ast::dumpPattern(*MatchNode->Arms[5].Pat), "(PathPat (NamedType Command Invoke) (Args (Rest const (Splice (Id dynRest)))))");
        EXPECT_EQ(ast::dumpPattern(*MatchNode->Arms[6].Pat), "(PathPat (NamedType Command Invoke) (Args (Rest (Splice (Id dynRest)))))");

        // 7-8: middle and leading rest bindings
        EXPECT_EQ(ast::dumpPattern(*MatchNode->Arms[7].Pat), "(PathPat (NamedType Event) (Args (BindPat const first) (Rest const mid) (BindPat const last)))");
        EXPECT_EQ(ast::dumpPattern(*MatchNode->Arms[8].Pat), "(PathPat (NamedType Event) (Args (Rest) (BindPat const tail)))");

        // 9: LL(3) distinction between pack index 'Ts...[0]' / '$(Pack)...[1]' and rest items inside PathPattern
        const auto* MixedPat = ast::dynCast<ast::PathPattern>(MatchNode->Arms[9].Pat);
        ASSERT_NE(MixedPat, nullptr);
        ASSERT_EQ(MixedPat->Args.Args.size(), 5U);
        EXPECT_FALSE(MixedPat->Args.Args[0].IsRest);
        EXPECT_TRUE(ast::isa<ast::PathPattern>(MixedPat->Args.Args[0].SubPattern));
        EXPECT_FALSE(MixedPat->Args.Args[1].IsRest);
        EXPECT_TRUE(ast::isa<ast::PathPattern>(MixedPat->Args.Args[1].SubPattern));
        EXPECT_TRUE(MixedPat->Args.Args[2].HasLabel);
        EXPECT_TRUE(MixedPat->Args.Args[3].HasLabel);
        EXPECT_TRUE(MixedPat->Args.Args[4].IsRest);
        EXPECT_FALSE(MixedPat->Args.Args[4].HasRestName);

        // Reject named-arg rest syntax and discard-named rest binding
        expectHasDiagnostic("func f() -> void { match (x) { Point(a = const args...) => {} } }", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("func f() -> void { match (x) { Command.Invoke(var _...) => {} } }", DiagnosticKind::ParserExpectedToken);
    }

    // Reference iteration binds one name and preserves the mutability of the ampersand prefix.
    TEST_F(ParserTest, ParsesForInReferenceBindings)
    {
        EXPECT_EQ(dumpFuncBody("for (&x in a) {} for (&const y in b) {}"), "(Block (For (ForIn ref x in (Id a)) (Block)) (For (ForIn const ref y in (Id b)) (Block)))");
        expectHasDiagnostic("func f() -> void { for (&(x, y) in xs) {} }", DiagnosticKind::ParserInvalidSyntax);
    }

    // Statement-level comptime for parses explicit ref and const ref single-name aliases, distinguishes const ref from const value bindings via LL(2), and rejects ref/const ref in runtime for, declaration-level comptime for, tuple destructuring, and classic for headers.
    TEST_F(ParserTest, ParsesComptimeForRefBindingsAndRejectsInvalidRefForInForms)
    {
        const std::string Source = "comptime for (ref x in a) { x = 0; }\ncomptime for (const ref rx: *i32 in a) { _ = rx; }\ncomptime for (const ref $(name) in args) ${ _ = $(name); }\ncomptime for (const ref _ in args) {}\ncomptime for (const c in a) { _ = c; }\n";
        const auto Unit = parseSource("func f() -> void {\n" + Source + "}");
        ASSERT_TRUE(Unit.Succeeded);
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        const auto* Fn = ast::cast<ast::FuncDecl>(Unit.Root->Items[0]);
        ASSERT_EQ(Fn->Body->Statements.size(), 5U);

        const auto* RefLoop = ast::dynCast<ast::ComptimeForStmt>(Fn->Body->Statements[0]);
        ASSERT_NE(RefLoop, nullptr);
        ASSERT_TRUE(RefLoop->Header.IsForIn);
        EXPECT_EQ(RefLoop->Header.ForIn.RefModifier, ast::ParamModifierKind::Ref);
        EXPECT_FALSE(RefLoop->Header.ForIn.HasMutability);
        EXPECT_EQ(RefLoop->Header.ForIn.Mutability, ast::MutabilityKind::Var);
        EXPECT_EQ(ast::dumpStmt(*RefLoop), "(ComptimeFor (ForIn ref x in (Id a)) (Block (Assign = (Id x) (Int 0))))");

        const auto* ConstRefLoop = ast::dynCast<ast::ComptimeForStmt>(Fn->Body->Statements[1]);
        ASSERT_NE(ConstRefLoop, nullptr);
        ASSERT_TRUE(ConstRefLoop->Header.IsForIn);
        EXPECT_EQ(ConstRefLoop->Header.ForIn.RefModifier, ast::ParamModifierKind::ConstRef);
        EXPECT_FALSE(ConstRefLoop->Header.ForIn.HasMutability);
        EXPECT_EQ(ConstRefLoop->Header.ForIn.Mutability, ast::MutabilityKind::Const);
        EXPECT_EQ(ast::dumpStmt(*ConstRefLoop), "(ComptimeFor (ForIn const ref rx : (Pointer (NamedType i32)) in (Id a)) (Block (Assign = (Discard) (Id rx))))");

        const auto* SpliceRefLoop = ast::dynCast<ast::ComptimeForStmt>(Fn->Body->Statements[2]);
        ASSERT_NE(SpliceRefLoop, nullptr);
        EXPECT_EQ(SpliceRefLoop->Header.ForIn.RefModifier, ast::ParamModifierKind::ConstRef);
        EXPECT_EQ(ast::dumpStmt(*SpliceRefLoop), "(ComptimeFor (ForIn const ref (Splice (Id name)) in (Id args)) (SpliceBlock (Assign = (Discard) (Splice (Id name)))))");

        const auto* DiscardRefLoop = ast::dynCast<ast::ComptimeForStmt>(Fn->Body->Statements[3]);
        ASSERT_NE(DiscardRefLoop, nullptr);
        EXPECT_EQ(DiscardRefLoop->Header.ForIn.RefModifier, ast::ParamModifierKind::ConstRef);
        EXPECT_EQ(ast::dumpStmt(*DiscardRefLoop), "(ComptimeFor (ForIn const ref _ in (Id args)) (Block))");

        const auto* ConstCopyLoop = ast::dynCast<ast::ComptimeForStmt>(Fn->Body->Statements[4]);
        ASSERT_NE(ConstCopyLoop, nullptr);
        ASSERT_TRUE(ConstCopyLoop->Header.IsForIn);
        EXPECT_EQ(ConstCopyLoop->Header.ForIn.RefModifier, ast::ParamModifierKind::None);
        EXPECT_TRUE(ConstCopyLoop->Header.ForIn.HasMutability);
        EXPECT_EQ(ConstCopyLoop->Header.ForIn.Mutability, ast::MutabilityKind::Const);
        EXPECT_EQ(ast::dumpStmt(*ConstCopyLoop), "(ComptimeFor (ForIn const c in (Id a)) (Block (Assign = (Discard) (Id c))))");

        // Reject ref / const ref in runtime for-in, declaration-level comptime for, tuple destructuring, and classic for headers.
        expectHasDiagnostic("func f() -> void { for (ref x in a) {} }", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("func f() -> void { for (const ref x in a) {} }", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("comptime for (ref x in Ts) ${}", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("struct S { comptime for (const ref x in Ts) ${} }", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("interface I { comptime for (ref x in Ts) ${} }", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("func f() -> void { comptime for (ref (a, b) in xs) {} }", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("func f() -> void { comptime for (const ref (a, b) in xs) {} }", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("func f() -> void { comptime for (const ref i = 0; i < 4; i += 1) {} }", DiagnosticKind::ParserExpectedToken);
    }

    // Statement-level comptime break and comptime continue parse distinctly from runtime break/continue across blocks, splice blocks, comptime match bare arms, and statement quote slots, while rejecting invalid forms.
    TEST_F(ParserTest, ParsesComptimeBreakAndContinueStatements)
    {
        const std::string Source = "outer: comptime for (x in args) {\n    comptime if (i == 1) {\n        comptime continue outer;\n    }\n    comptime match (typeof(x)) {\n        string => comptime break;\n        void => comptime continue;\n        _ => process(x);\n    }\n    if (x == 0) {\n        break outer;\n    }\n    while (flag) {\n        continue;\n    }\n}\nct: comptime for (i in 0..3) ${\n    comptime if (i == 2) ${ comptime break ct; }\n}\n";
        const auto Unit = parseSource("func f() -> void {\n" + Source + "}");
        ASSERT_TRUE(Unit.Succeeded);
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        const auto* Fn = ast::cast<ast::FuncDecl>(Unit.Root->Items[0]);
        ASSERT_EQ(Fn->Body->Statements.size(), 2U);

        const auto* OuterLoop = ast::dynCast<ast::LabeledLoopStmt>(Fn->Body->Statements[0]);
        ASSERT_NE(OuterLoop, nullptr);
        const auto* OuterCtFor = ast::dynCast<ast::ComptimeForStmt>(OuterLoop->Loop);
        ASSERT_NE(OuterCtFor, nullptr);
        ASSERT_EQ(OuterCtFor->Body.Kind, ast::ComptimeStmtBranchKind::Block);
        ASSERT_EQ(OuterCtFor->Body.Block->Statements.size(), 4U);

        const auto* CtIf = ast::dynCast<ast::ComptimeIfStmt>(OuterCtFor->Body.Block->Statements[0]);
        ASSERT_NE(CtIf, nullptr);
        ASSERT_EQ(CtIf->ThenBranch.Block->Statements.size(), 1U);
        const auto* CtContinue = ast::dynCast<ast::ComptimeContinueStmt>(CtIf->ThenBranch.Block->Statements[0]);
        ASSERT_NE(CtContinue, nullptr);
        ASSERT_TRUE(CtContinue->Label.valid());
        EXPECT_EQ(Unit.Context.nameText(CtContinue->Label), "outer");
        EXPECT_EQ(ast::dumpStmt(*CtContinue), "(ComptimeContinue outer)");

        const auto* CtMatch = ast::dynCast<ast::ComptimeMatchStmt>(OuterCtFor->Body.Block->Statements[1]);
        ASSERT_NE(CtMatch, nullptr);
        ASSERT_EQ(CtMatch->Arms.size(), 3U);
        ASSERT_EQ(CtMatch->Arms[0].BodyKind, ast::ComptimeMatchStmtBodyKind::Stmt);
        const auto* ArmBreak = ast::dynCast<ast::ComptimeBreakStmt>(CtMatch->Arms[0].Body);
        ASSERT_NE(ArmBreak, nullptr);
        EXPECT_FALSE(ArmBreak->Label.valid());
        EXPECT_EQ(ast::dumpStmt(*ArmBreak), "(ComptimeBreak)");
        const auto* ArmContinue = ast::dynCast<ast::ComptimeContinueStmt>(CtMatch->Arms[1].Body);
        ASSERT_NE(ArmContinue, nullptr);
        EXPECT_FALSE(ArmContinue->Label.valid());
        EXPECT_EQ(ast::dumpStmt(*ArmContinue), "(ComptimeContinue)");

        const auto* RuntimeIf = ast::dynCast<ast::IfStmt>(OuterCtFor->Body.Block->Statements[2]);
        ASSERT_NE(RuntimeIf, nullptr);
        ASSERT_EQ(RuntimeIf->ThenBlock->Statements.size(), 1U);
        const auto* RuntimeBreak = ast::dynCast<ast::BreakStmt>(RuntimeIf->ThenBlock->Statements[0]);
        ASSERT_NE(RuntimeBreak, nullptr);
        EXPECT_EQ(ast::dumpStmt(*RuntimeBreak), "(Break outer)");

        const auto* SpliceLoop = ast::dynCast<ast::LabeledLoopStmt>(Fn->Body->Statements[1]);
        ASSERT_NE(SpliceLoop, nullptr);
        const auto* SpliceCtFor = ast::dynCast<ast::ComptimeForStmt>(SpliceLoop->Loop);
        ASSERT_NE(SpliceCtFor, nullptr);
        EXPECT_EQ(ast::dumpStmt(*SpliceCtFor), "(ComptimeFor (ForIn i in (Range .. (Int 0) (Int 3))) (SpliceBlock (ComptimeIf (Bin == (Id i) (Int 2)) (SpliceBlock (ComptimeBreak ct)))))");

        // Statement quote slot parses comptime break/continue alongside runtime break/continue.
        auto QuoteUnit = parseSource("const Q: i32 = quote[CodeKind.Stmt] { comptime continue outer; comptime break; break; };");
        ASSERT_TRUE(QuoteUnit.Succeeded);
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        const auto* Var = ast::cast<ast::VarDecl>(QuoteUnit.Root->Items[0]);
        const auto* Quote = ast::cast<ast::QuoteExpr>(Var->Bindings[0].Init);
        const ParsedCodeSlot Slot = parseCodeSlot(Context, QuoteUnit.Context, ast::CodeSlotKind::Stmt, Quote->Tokens, QuoteUnit.Source, Quote->getSourceRange());
        ASSERT_TRUE(Slot.Succeeded);
        ASSERT_EQ(Slot.Statements.size(), 3U);
        EXPECT_EQ(ast::dumpStmt(*Slot.Statements[0]), "(ComptimeContinue outer)");
        EXPECT_EQ(ast::dumpStmt(*Slot.Statements[1]), "(ComptimeBreak)");
        EXPECT_EQ(ast::dumpStmt(*Slot.Statements[2]), "(Break)");

        expectHasDiagnostic("func f() -> void { comptime break outer }", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("func f() -> void { comptime continue }", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("func f() -> void { defer comptime break; }", DiagnosticKind::ParserExpectedToken);
    }

    // Unsafe blocks, unsafe expressions, local unsafe functions, attributed unsafe func types, and quote replay of unsafe statements parse deterministically without ambiguity.
    TEST_F(ParserTest, ParsesUnsafeBlocksExpressionsAndLocalFunctions)
    {
        const std::string Dump = dumpFuncBody("unsafe { *p = 1; }\nunsafe(*p) = 2;\nconst v = unsafe(*p).field;\nunsafe func helper(p: ptr[i32]) -> i32 { return *p; }\n#[inline] unsafe func fastHelper() -> void {}\nunsafe func(i32) -> i32;\n#[abi(\"C\")] unsafe func(i32) -> i32;\nmatch (flag) { true => unsafe { free(p); } false => {} }\ndefer unsafe(free(p));\n");
        EXPECT_EQ(Dump, "(Block (UnsafeBlock (Block (Assign = (Unary * (Id p)) (Int 1)))) (Assign = (Unsafe (Unary * (Id p))) (Int 2)) (DeclStmt (VarDecl const (Bind v = (Member (Unsafe (Unary * (Id p))) field)))) (DeclStmt (FuncDecl unsafe helper (Params (Param p (NamedType ptr[(Id i32)]))) -> (NamedType i32) (Block (Return (Unary * (Id p)))))) (DeclStmt (FuncDecl (Attr (Item (NamedType inline))) unsafe fastHelper (Params) -> (NamedType void) (Block))) (ExprStmt (FuncTypeExpr (FuncType unsafe (Params ((NamedType i32))) -> (NamedType i32)))) (ExprStmt (FuncTypeExpr (FuncType (Attr (Item (NamedType abi) (Args (Str \"C\")))) unsafe (Params ((NamedType i32))) -> (NamedType i32)))) (MatchStmt (Id flag) (Arm (LitPat true) => (UnsafeBlock (Block (ExprStmt (Call (Id free) (Id p)))))) (Arm (LitPat false) => (Block))) (Defer (ExprStmt (Unsafe (Call (Id free) (Id p))))))");

        expectHasDiagnostic("func f() -> void { unsafe var x = 1; }", DiagnosticKind::ParserUnexpectedToken);
        expectHasDiagnostic("func f() -> void { unsafe *p; }", DiagnosticKind::ParserUnexpectedToken);
    }
} // namespace ink::frontend::parser::test
