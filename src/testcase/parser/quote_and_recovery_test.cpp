#include "../core/support/environment_test_support.h"
#include "parser_test_support.h"

namespace ink::frontend::parser::test
{
    // QuoteExpr collects balanced token trees, parses current-stage $(Expr) splices, preserves ${...}, and tracks multi-stage $$+(...) escape depths.
    TEST_F(ParserTest, ParsesQuoteTokenTreesAndMultiStageEscapes)
    {
        const std::string Dump = dumpExprSource("quote[CodeKind.Expr] { $(lhs) + $$(inner) + $$$(deep) + ${ var x = 1; } + [1, (2)] }");
        EXPECT_EQ(Dump, "(Quote [(Member (Id CodeKind) Expr)] (QSplice (Id lhs)) (QRaw PLUS) (QEscaped 2 (QRaw IDENTIFIER inner)) (QRaw PLUS) (QEscaped 3 (QRaw IDENTIFIER deep)) (QRaw PLUS) (QSpliceBrace (QRaw KW_VAR) (QRaw IDENTIFIER x) (QRaw ASSIGN) (QRaw INTEGER_LITERAL 1) (QRaw SEMICOLON)) (QRaw PLUS) (QGroup [] (QRaw INTEGER_LITERAL 1) (QRaw COMMA) (QGroup () (QRaw INTEGER_LITERAL 2))))");
    }

    // Multi-entry parseCodeSlot supports all 12 CodeKind grammar slots, preserves splice substitution indices, and strips one '$' per quote stage.
    TEST_F(ParserTest, ParsesAllTwelveCodeSlotsFromQuoteTemplates)
    {
        auto ParseQuoteFromExpr = [&](std::string QuoteSource, ast::CodeSlotKind Slot) -> std::pair<ParsedUnit, ParsedCodeSlot>
        {
            ParsedUnit Unit = parseSource("const Q: i32 = " + std::move(QuoteSource) + ";");
            EXPECT_TRUE(Unit.Succeeded);
            EXPECT_TRUE(Diagnostics.diagnostics().empty());
            const auto* Var = ast::cast<ast::VarDecl>(Unit.Root->Items[0]);
            const auto* Quote = ast::cast<ast::QuoteExpr>(Var->Bindings[0].Init);
            ParsedCodeSlot SlotResult = parseCodeSlot(Context, Unit.Context, Slot, Quote->Tokens, Unit.Source, Quote->getSourceRange());
            return {std::move(Unit), SlotResult};
        };

        // 1. CodeKind.Expr with atomic splice precedence and chained tuple index inside quote replay.
        {
            auto [Unit, Slot] = ParseQuoteFromExpr("quote[CodeKind.Expr] { $(a) * t.0.1 }", ast::CodeSlotKind::Expr);
            ASSERT_TRUE(Slot.Succeeded);
            EXPECT_EQ(ast::dumpExpr(*Slot.Expression), "(Bin * (Splice@1#0 (Id a)) (TupleIdx (TupleIdx (Id t) 0) 1))");
        }
        // 2. CodeKind.Stmt including '${ ... }' passthrough without stripping '$'.
        {
            auto [Unit, Slot] = ParseQuoteFromExpr("quote[CodeKind.Stmt] { comptime if (C) ${ var $(n) = 1; } return x; }", ast::CodeSlotKind::Stmt);
            ASSERT_TRUE(Slot.Succeeded);
            ASSERT_EQ(Slot.Statements.size(), 2U);
            EXPECT_EQ(ast::dumpStmt(*Slot.Statements[0]), "(ComptimeIf (Id C) (SpliceBlock (DeclStmt (VarDecl var (Bind (Splice@1#0 (Id n)) = (Int 1))))))");
        }
        // 3. CodeKind.Decl (and verifies imports are rejected in CodeKind.Decl).
        {
            auto [Unit, Slot] = ParseQuoteFromExpr("quote[CodeKind.Decl] { func $(fnName)() -> void {} }", ast::CodeSlotKind::Decl);
            ASSERT_TRUE(Slot.Succeeded);
            ASSERT_EQ(Slot.Decls.size(), 1U);
            EXPECT_EQ(ast::dumpDecl(*Slot.Decls[0]), "(FuncDecl (Splice@1#0 (Id fnName)) (Params) -> (NamedType void) (Block))");

            auto [BadUnit, BadSlot] = ParseQuoteFromExpr("quote[CodeKind.Decl] { import foo; }", ast::CodeSlotKind::Decl);
            EXPECT_FALSE(BadSlot.Succeeded);
        }
        // 4. CodeKind.TypeMember
        {
            auto [Unit, Slot] = ParseQuoteFromExpr("quote[CodeKind.TypeMember] { var x: i32; func m(self) -> void {} }", ast::CodeSlotKind::TypeMember);
            ASSERT_TRUE(Slot.Succeeded);
            ASSERT_EQ(Slot.Decls.size(), 2U);
        }
        // 5. CodeKind.InterfaceMember
        {
            auto [Unit, Slot] = ParseQuoteFromExpr("quote[CodeKind.InterfaceMember] { assoc Item; func next(ref self) -> void; }", ast::CodeSlotKind::InterfaceMember);
            ASSERT_TRUE(Slot.Succeeded);
            ASSERT_EQ(Slot.Decls.size(), 2U);
        }
        // 6. CodeKind.Param (non-empty with modifiers/splices/packs/variadic, empty ParamList?, and invalid trailing tokens)
        {
            auto [Unit, Slot] = ParseQuoteFromExpr("quote[CodeKind.Param] { a: i32, ref $(dynName): string = \"x\", $(more)..., ... }", ast::CodeSlotKind::Param);
            ASSERT_TRUE(Slot.Succeeded);
            ASSERT_EQ(Slot.Params.Params.size(), 3U);
            EXPECT_FALSE(Slot.Params.Params[0].IsSplice);
            EXPECT_FALSE(Slot.Params.Params[1].IsSplice);
            EXPECT_EQ(Slot.Params.Params[1].Name.Kind, ast::BindingNameKind::Splice);
            EXPECT_TRUE(Slot.Params.Params[2].IsSplice);
            EXPECT_TRUE(Slot.Params.HasCVariadic);
            EXPECT_EQ(ast::dumpParamList(Slot.Params), "(Params (Param a (NamedType i32)) (Param ref (Splice@1#0 (Id dynName)) (NamedType string) = (Str \"x\")) (ParamSplice (Splice@1#1 (Id more))) ...)");

            auto [EmptyUnit, EmptySlot] = ParseQuoteFromExpr("quote[CodeKind.Param] {}", ast::CodeSlotKind::Param);
            ASSERT_TRUE(EmptySlot.Succeeded);
            EXPECT_TRUE(EmptySlot.Params.Params.empty());
            EXPECT_FALSE(EmptySlot.Params.HasCVariadic);

            auto [TrailingUnit, TrailingSlot] = ParseQuoteFromExpr("quote[CodeKind.Param] { ..., x: i32 }", ast::CodeSlotKind::Param);
            EXPECT_FALSE(TrailingSlot.Succeeded);

            auto [MissingCommaUnit, MissingCommaSlot] = ParseQuoteFromExpr("quote[CodeKind.Param] { a: i32 b: i32 }", ast::CodeSlotKind::Param);
            EXPECT_FALSE(MissingCommaSlot.Succeeded);
        }
        // 7. CodeKind.MatchStmtArm
        {
            auto [Unit, Slot] = ParseQuoteFromExpr("quote[CodeKind.MatchStmtArm] { 1 => return 1; $(more); }", ast::CodeSlotKind::MatchStmtArm);
            ASSERT_TRUE(Slot.Succeeded);
            ASSERT_EQ(Slot.MatchStmtArms.size(), 2U);
            EXPECT_TRUE(Slot.MatchStmtArms[1].IsSplice);
        }
        // 8. CodeKind.ComptimeMatchStmtArm (covers splice block, SpliceDecl body, splice-led call statement, and splice arm with preparsed substitutions)
        {
            auto [Unit, Slot] = ParseQuoteFromExpr("quote[CodeKind.ComptimeMatchStmtArm] { 1 => ${ var a = 1; } 2 => $(bodyStmts); 3 => $(callee)(); $(more); }", ast::CodeSlotKind::ComptimeMatchStmtArm);
            ASSERT_TRUE(Slot.Succeeded);
            ASSERT_EQ(Slot.ComptimeMatchStmtArms.size(), 4U);
            EXPECT_EQ(Slot.ComptimeMatchStmtArms[0].BodyKind, ast::ComptimeMatchStmtBodyKind::SpliceBlock);
            EXPECT_TRUE(ast::isa<ast::SpliceBlockStmt>(Slot.ComptimeMatchStmtArms[0].Body));
            EXPECT_EQ(Slot.ComptimeMatchStmtArms[1].BodyKind, ast::ComptimeMatchStmtBodyKind::SpliceDecl);
            ASSERT_NE(Slot.ComptimeMatchStmtArms[1].BodySplice, nullptr);
            EXPECT_EQ(ast::dumpDecl(*Slot.ComptimeMatchStmtArms[1].BodySplice), "(SpliceDecl (Splice@1#0 (Id bodyStmts)))");
            EXPECT_EQ(Slot.ComptimeMatchStmtArms[2].BodyKind, ast::ComptimeMatchStmtBodyKind::Stmt);
            ASSERT_NE(Slot.ComptimeMatchStmtArms[2].Body, nullptr);
            EXPECT_EQ(ast::dumpStmt(*Slot.ComptimeMatchStmtArms[2].Body), "(ExprStmt (Call (Splice@1#1 (Id callee))))");
            EXPECT_TRUE(Slot.ComptimeMatchStmtArms[3].IsSplice);
            ASSERT_NE(Slot.ComptimeMatchStmtArms[3].Splice, nullptr);
            EXPECT_EQ(ast::dumpDecl(*Slot.ComptimeMatchStmtArms[3].Splice), "(SpliceDecl (Splice@1#2 (Id more)))");
        }
        // 9. CodeKind.MatchExprArm (both non-empty and empty 0-arm sequence)
        {
            auto [Unit, Slot] = ParseQuoteFromExpr("quote[CodeKind.MatchExprArm] { 1 => 10, $(extra), }", ast::CodeSlotKind::MatchExprArm);
            ASSERT_TRUE(Slot.Succeeded);
            ASSERT_EQ(Slot.MatchExprArms.size(), 2U);
            EXPECT_TRUE(Slot.MatchExprArms[1].IsSplice);

            auto [EmptyUnit, EmptySlot] = ParseQuoteFromExpr("quote[CodeKind.MatchExprArm] {}", ast::CodeSlotKind::MatchExprArm);
            ASSERT_TRUE(EmptySlot.Succeeded);
            EXPECT_TRUE(EmptySlot.MatchExprArms.empty());
        }
        // 10. CodeKind.DeclMatchArm
        {
            auto [Unit, Slot] = ParseQuoteFromExpr("quote[CodeKind.DeclMatchArm] { 1 => ${ var a: i32; } $(more); }", ast::CodeSlotKind::DeclMatchArm);
            ASSERT_TRUE(Slot.Succeeded);
            ASSERT_EQ(Slot.ComptimeDeclMatchArms.size(), 2U);
        }
        // 11. CodeKind.TypeMemberMatchArm
        {
            auto [Unit, Slot] = ParseQuoteFromExpr("quote[CodeKind.TypeMemberMatchArm] { 1 => ${ case A; } $(more); }", ast::CodeSlotKind::TypeMemberMatchArm);
            ASSERT_TRUE(Slot.Succeeded);
            ASSERT_EQ(Slot.ComptimeDeclMatchArms.size(), 2U);
        }
        // 12. CodeKind.InterfaceMatchArm
        {
            auto [Unit, Slot] = ParseQuoteFromExpr("quote[CodeKind.InterfaceMatchArm] { 1 => ${ assoc X; } $(more); }", ast::CodeSlotKind::InterfaceMatchArm);
            ASSERT_TRUE(Slot.Succeeded);
            ASSERT_EQ(Slot.ComptimeDeclMatchArms.size(), 2U);
        }
        // Multi-stage nested quote: '$$(x)' becomes an inner Splice, '$(y)' becomes an outer Substitution, and '$$($(z))' becomes an inner Splice containing an outer SpliceExpr.
        {
            auto [Unit, OuterSlot] = ParseQuoteFromExpr("quote[CodeKind.Expr] { quote[CodeKind.Expr] { $$(x) + $(y) + $$($(z)) } }", ast::CodeSlotKind::Expr);
            ASSERT_TRUE(OuterSlot.Succeeded);
            const auto* InnerQuote = ast::dynCast<ast::QuoteExpr>(OuterSlot.Expression);
            ASSERT_NE(InnerQuote, nullptr);
            ASSERT_EQ(InnerQuote->Tokens.size(), 5U);
            EXPECT_EQ(InnerQuote->Tokens[0].Kind, ast::QuoteTokenKind::Splice);
            EXPECT_EQ(ast::dumpExpr(*InnerQuote->Tokens[0].Splice), "(Id x)");
            EXPECT_EQ(InnerQuote->Tokens[2].Kind, ast::QuoteTokenKind::Substitution);
            EXPECT_EQ(ast::dumpExpr(*InnerQuote->Tokens[2].Splice), "(Splice@1#0 (Id y))");
            EXPECT_EQ(InnerQuote->Tokens[4].Kind, ast::QuoteTokenKind::Splice);
            EXPECT_EQ(ast::dumpExpr(*InnerQuote->Tokens[4].Splice), "(Splice@1#1 (Id z))");
            EXPECT_EQ(ast::dumpExpr(*InnerQuote), "(Quote [(Member (Id CodeKind) Expr)] (QSplice (Id x)) (QRaw PLUS) (QSubst (Splice@1#0 (Id y))) (QRaw PLUS) (QSplice (Splice@1#1 (Id z))))");
        }
    }

    // Parameter list splices '$(Expr)...' parse cleanly in functions, instance methods, attributes, decorators, lambdas, and quote replays while rejecting modifier-prefixed parameter splices.
    TEST_F(ParserTest, ParsesParameterListSplicesInFunctionsMethodsAndLambdas)
    {
        EXPECT_EQ(dumpSource("func f($(params)...) -> void {}"), "(TranslationUnit (FuncDecl f (Params (ParamSplice (Splice (Id params)))) -> (NamedType void) (Block)))");
        EXPECT_EQ(dumpSource("func f(a: i32, $(mid)..., $(dynName): T = 1, rest: Ts...) -> void {}"), "(TranslationUnit (FuncDecl f (Params (Param a (NamedType i32)) (ParamSplice (Splice (Id mid))) (Param (Splice (Id dynName)) (NamedType T) = (Int 1)) (Param rest (NamedType Ts) ...)) -> (NamedType void) (Block)))");
        EXPECT_EQ(dumpSource("struct S { func m(self, $(params)...) -> void {} }"), "(TranslationUnit (struct S (Members (FuncDecl m (Self value) (Params (ParamSplice (Splice (Id params)))) -> (NamedType void) (Block)))))");
        EXPECT_EQ(dumpSource("attribute[target = MetaTarget.Field] tag($(params)...);"), "(TranslationUnit (AttributeDecl (Options (target (Member (Id MetaTarget) Field))) tag (Params (ParamSplice (Splice (Id params))))))");
        EXPECT_EQ(dumpSource("decorator[target = MetaTarget.AnyFunc] deco($(params)...) -> void {}"), "(TranslationUnit (DecoratorDecl (Options (target (Member (Id MetaTarget) AnyFunc))) deco (Params (ParamSplice (Splice (Id params)))) -> (NamedType void) (Block)))");
        EXPECT_EQ(dumpExprSource("lambda($(params)...) => 0"), "(Lambda (Params (ParamSplice (Splice (Id params)))) (Int 0))");
        EXPECT_EQ(dumpExprSource("lambda(x, $(rest)..., $(dynName): i32 = 1, $(bare), $(defOnly) = 2) => x"), "(Lambda (Params (x) (ParamSplice (Splice (Id rest))) ((Splice (Id dynName)) : (NamedType i32) = (Int 1)) ((Splice (Id bare))) ((Splice (Id defOnly)) = (Int 2))) (Id x))");

        // Quote replay preserves preparsed substitution indices on parameter list splices in both function declarations and lambdas.
        {
            ParsedUnit Unit = parseSource("const Q: i32 = quote[CodeKind.Decl] { func $(\"async_\" + m.name)($(params)...) -> void {} };");
            ASSERT_TRUE(Unit.Succeeded);
            const auto* Var = ast::cast<ast::VarDecl>(Unit.Root->Items[0]);
            const auto* Quote = ast::cast<ast::QuoteExpr>(Var->Bindings[0].Init);
            const ParsedCodeSlot Slot = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Decl, Quote->Tokens, Unit.Source, Quote->getSourceRange());
            ASSERT_TRUE(Slot.Succeeded);
            ASSERT_EQ(Slot.Decls.size(), 1U);
            EXPECT_EQ(ast::dumpDecl(*Slot.Decls[0]), "(FuncDecl (Splice@1#0 (Bin + (Str \"async_\") (Member (Id m) name))) (Params (ParamSplice (Splice@1#1 (Id params)))) -> (NamedType void) (Block))");
        }
        {
            ParsedUnit Unit = parseSource("const Q: i32 = quote[CodeKind.Expr] { lambda($(params)...) => 0 };");
            ASSERT_TRUE(Unit.Succeeded);
            const auto* Var = ast::cast<ast::VarDecl>(Unit.Root->Items[0]);
            const auto* Quote = ast::cast<ast::QuoteExpr>(Var->Bindings[0].Init);
            const ParsedCodeSlot Slot = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, Quote->Tokens, Unit.Source, Quote->getSourceRange());
            ASSERT_TRUE(Slot.Succeeded);
            EXPECT_EQ(ast::dumpExpr(*Slot.Expression), "(Lambda (Params (ParamSplice (Splice@1#0 (Id params)))) (Int 0))");
        }

        // Parameter modifiers ('ref' / 'const ref') cannot precede a parameter list splice '$(Expr)...'.
        expectHasDiagnostic("func bad(ref $(params)...) -> void {}", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("func bad(const ref $(params)...) -> void {}", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("const F: i32 = lambda(ref $(params)...) => 0;", DiagnosticKind::ParserUnclosedDelimiter);
        expectHasDiagnostic("const F: i32 = lambda(const ref $(params)...) => 0;", DiagnosticKind::ParserUnclosedDelimiter);
    }

    // Consecutive multi-stage parseCodeSlot replays assign unique absolute SubstitutionOwner IDs per replay and preserve outer owners without AST rewriting or mutation.
    TEST_F(ParserTest, PreservesSubstitutionOwnersAcrossConsecutiveNestedQuoteReplays)
    {
        auto ParseTopQuote = [&](std::string QuoteSource) -> std::pair<ParsedUnit, const ast::QuoteExpr*>
        {
            ParsedUnit Unit = parseSource("const Q: i32 = " + std::move(QuoteSource) + ";");
            EXPECT_TRUE(Unit.Succeeded);
            EXPECT_TRUE(Diagnostics.diagnostics().empty());
            const auto* Var = ast::cast<ast::VarDecl>(Unit.Root->Items[0]);
            const auto* Quote = ast::cast<ast::QuoteExpr>(Var->Bindings[0].Init);
            return {std::move(Unit), Quote};
        };

        // Two-level replay: outer replay gets owner 1, inner replay gets owner 2, outer '$(y)' and nested '$(z)' keep owner 1 untouched, and repeating the inner replay allocates owner 3 without mutating InnerQuote.
        {
            auto [Unit, OuterQuote] = ParseTopQuote("quote[CodeKind.Expr] { quote[CodeKind.Expr] { $$(x) + $(y) + $$($(z)) } }");
            const ParsedCodeSlot FirstReplay = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, OuterQuote->Tokens, Unit.Source, OuterQuote->getSourceRange());
            ASSERT_TRUE(FirstReplay.Succeeded);
            EXPECT_EQ(FirstReplay.SubstitutionOwner, 1U);
            const auto* InnerQuote = ast::dynCast<ast::QuoteExpr>(FirstReplay.Expression);
            ASSERT_NE(InnerQuote, nullptr);

            const ParsedCodeSlot SecondReplay = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, InnerQuote->Tokens, Unit.Source, InnerQuote->getSourceRange());
            ASSERT_TRUE(SecondReplay.Succeeded);
            EXPECT_EQ(SecondReplay.SubstitutionOwner, 2U);
            EXPECT_EQ(ast::dumpExpr(*SecondReplay.Expression), "(Bin + (Bin + (Splice@2#0 (Id x)) (Splice@1#0 (Id y))) (Splice@2#1 (Splice@1#1 (Id z))))");

            const auto* OuterAdd = ast::dynCast<ast::BinaryExpr>(SecondReplay.Expression);
            ASSERT_NE(OuterAdd, nullptr);
            const auto* LeftAdd = ast::dynCast<ast::BinaryExpr>(OuterAdd->Left);
            ASSERT_NE(LeftAdd, nullptr);
            const auto* SpliceX = ast::dynCast<ast::SpliceExpr>(LeftAdd->Left);
            const auto* SpliceY = ast::dynCast<ast::SpliceExpr>(LeftAdd->Right);
            const auto* SpliceOuterZ = ast::dynCast<ast::SpliceExpr>(OuterAdd->Right);
            ASSERT_NE(SpliceX, nullptr);
            ASSERT_NE(SpliceY, nullptr);
            ASSERT_NE(SpliceOuterZ, nullptr);
            const auto* SpliceInnerZ = ast::dynCast<ast::SpliceExpr>(SpliceOuterZ->Inner);
            ASSERT_NE(SpliceInnerZ, nullptr);

            EXPECT_TRUE(SpliceX->belongsToQuoteOwner(SecondReplay.SubstitutionOwner));
            EXPECT_FALSE(SpliceX->belongsToQuoteOwner(FirstReplay.SubstitutionOwner));
            EXPECT_EQ(SpliceX->SubstitutionIndex, 0U);
            EXPECT_TRUE(SpliceY->belongsToQuoteOwner(FirstReplay.SubstitutionOwner));
            EXPECT_FALSE(SpliceY->belongsToQuoteOwner(SecondReplay.SubstitutionOwner));
            EXPECT_EQ(SpliceY->SubstitutionIndex, 0U);
            EXPECT_TRUE(SpliceOuterZ->belongsToQuoteOwner(SecondReplay.SubstitutionOwner));
            EXPECT_EQ(SpliceOuterZ->SubstitutionIndex, 1U);
            EXPECT_TRUE(SpliceInnerZ->belongsToQuoteOwner(FirstReplay.SubstitutionOwner));
            EXPECT_EQ(SpliceInnerZ->SubstitutionIndex, 1U);

            // Replaying InnerQuote again allocates a fresh owner for inner splices while sharing the exact immutable outer SpliceExpr subtree.
            const auto* OriginalInnerZ = ast::dynCast<ast::SpliceExpr>(InnerQuote->Tokens[4].Splice);
            ASSERT_NE(OriginalInnerZ, nullptr);
            EXPECT_EQ(OriginalInnerZ, SpliceInnerZ);
            EXPECT_EQ(OriginalInnerZ->SubstitutionOwner, FirstReplay.SubstitutionOwner);
            const ParsedCodeSlot RepeatedReplay = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, InnerQuote->Tokens, Unit.Source, InnerQuote->getSourceRange());
            ASSERT_TRUE(RepeatedReplay.Succeeded);
            EXPECT_EQ(RepeatedReplay.SubstitutionOwner, 3U);
            EXPECT_EQ(ast::dumpExpr(*RepeatedReplay.Expression), "(Bin + (Bin + (Splice@3#0 (Id x)) (Splice@1#0 (Id y))) (Splice@3#1 (Splice@1#1 (Id z))))");
        }

        // Two-level replay with only an outer splice distinguishes '(Splice@1#0 (Id y))' from a current-replay '(Splice@2#0 (Id y))'.
        {
            auto [Unit, OuterQuote] = ParseTopQuote("quote[CodeKind.Expr] { quote[CodeKind.Expr] { $(y) } }");
            const ParsedCodeSlot FirstReplay = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, OuterQuote->Tokens, Unit.Source, OuterQuote->getSourceRange());
            ASSERT_TRUE(FirstReplay.Succeeded);
            EXPECT_EQ(FirstReplay.SubstitutionOwner, 1U);
            const auto* InnerQuote = ast::dynCast<ast::QuoteExpr>(FirstReplay.Expression);
            ASSERT_NE(InnerQuote, nullptr);

            const ParsedCodeSlot SecondReplay = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, InnerQuote->Tokens, Unit.Source, InnerQuote->getSourceRange());
            ASSERT_TRUE(SecondReplay.Succeeded);
            EXPECT_EQ(SecondReplay.SubstitutionOwner, 2U);
            EXPECT_EQ(ast::dumpExpr(*SecondReplay.Expression), "(Splice@1#0 (Id y))");
            const auto* SpliceY = ast::dynCast<ast::SpliceExpr>(SecondReplay.Expression);
            ASSERT_NE(SpliceY, nullptr);
            EXPECT_TRUE(SpliceY->belongsToQuoteOwner(FirstReplay.SubstitutionOwner));
            EXPECT_FALSE(SpliceY->belongsToQuoteOwner(SecondReplay.SubstitutionOwner));
            EXPECT_EQ(SpliceY->SubstitutionIndex, 0U);
        }

        // Three-level replay assigns distinct absolute owners 1, 2, and 3 across top-level and nested splice arguments '$$$(foo($$(w), $(z)))'.
        {
            auto [Unit, Stage0Quote] = ParseTopQuote("quote[CodeKind.Expr] { quote[CodeKind.Expr] { quote[CodeKind.Expr] { $$$(a) + $$(b) + $(c) + $$$(foo($$(w), $(z))) } } }");
            const ParsedCodeSlot FirstReplay = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, Stage0Quote->Tokens, Unit.Source, Stage0Quote->getSourceRange());
            ASSERT_TRUE(FirstReplay.Succeeded);
            EXPECT_EQ(FirstReplay.SubstitutionOwner, 1U);
            const auto* Stage1Quote = ast::dynCast<ast::QuoteExpr>(FirstReplay.Expression);
            ASSERT_NE(Stage1Quote, nullptr);

            const ParsedCodeSlot SecondReplay = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, Stage1Quote->Tokens, Unit.Source, Stage1Quote->getSourceRange());
            ASSERT_TRUE(SecondReplay.Succeeded);
            EXPECT_EQ(SecondReplay.SubstitutionOwner, 2U);
            const auto* Stage2Quote = ast::dynCast<ast::QuoteExpr>(SecondReplay.Expression);
            ASSERT_NE(Stage2Quote, nullptr);
            EXPECT_EQ(ast::dumpExpr(*Stage2Quote), "(Quote [(Member (Id CodeKind) Expr)] (QSplice (Id a)) (QRaw PLUS) (QSubst (Splice@2#0 (Id b))) (QRaw PLUS) (QSubst (Splice@1#0 (Id c))) (QRaw PLUS) (QSplice (Call (Id foo) (Splice@2#1 (Id w)) (Splice@1#1 (Id z)))))");

            const ParsedCodeSlot ThirdReplay = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, Stage2Quote->Tokens, Unit.Source, Stage2Quote->getSourceRange());
            ASSERT_TRUE(ThirdReplay.Succeeded);
            EXPECT_EQ(ThirdReplay.SubstitutionOwner, 3U);
            EXPECT_EQ(ast::dumpExpr(*ThirdReplay.Expression), "(Bin + (Bin + (Bin + (Splice@3#0 (Id a)) (Splice@2#0 (Id b))) (Splice@1#0 (Id c))) (Splice@3#1 (Call (Id foo) (Splice@2#1 (Id w)) (Splice@1#1 (Id z)))))");
        }
    }

    // Absolute SubstitutionOwner IDs remain consistent across nested QSubst trees, 2/3/4-level embedded QuoteExpr KindExpr vs Tokens, sibling quotes, expansion-site splices, and complex AST subtrees.
    TEST_F(ParserTest, PreservesSubstitutionOwnersAcrossMultiLevelSpliceAndQuoteBoundaries)
    {
        auto ParseTopQuote = [&](std::string QuoteSource) -> std::pair<ParsedUnit, const ast::QuoteExpr*>
        {
            ParsedUnit Unit = parseSource("const Q: i32 = " + std::move(QuoteSource) + ";");
            EXPECT_TRUE(Unit.Succeeded);
            EXPECT_TRUE(Diagnostics.diagnostics().empty());
            const auto* Var = ast::cast<ast::VarDecl>(Unit.Root->Items[0]);
            const auto* Quote = ast::cast<ast::QuoteExpr>(Var->Bindings[0].Init);
            return {std::move(Unit), Quote};
        };

        // 1. Outer QSubst containing a nested outer splice: '$$(foo($(z)))' across 3 quote levels preserves owner 2 on foo(...) and owner 1 on z.
        {
            auto [Unit, Stage0Quote] = ParseTopQuote("quote[CodeKind.Expr] { quote[CodeKind.Expr] { quote[CodeKind.Expr] { $$(foo($(z))) } } }");
            const ParsedCodeSlot FirstReplay = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, Stage0Quote->Tokens, Unit.Source, Stage0Quote->getSourceRange());
            ASSERT_TRUE(FirstReplay.Succeeded);
            const auto* Stage1Quote = ast::dynCast<ast::QuoteExpr>(FirstReplay.Expression);
            ASSERT_NE(Stage1Quote, nullptr);

            const ParsedCodeSlot SecondReplay = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, Stage1Quote->Tokens, Unit.Source, Stage1Quote->getSourceRange());
            ASSERT_TRUE(SecondReplay.Succeeded);
            const auto* Stage2Quote = ast::dynCast<ast::QuoteExpr>(SecondReplay.Expression);
            ASSERT_NE(Stage2Quote, nullptr);
            EXPECT_EQ(ast::dumpExpr(*Stage2Quote), "(Quote [(Member (Id CodeKind) Expr)] (QSubst (Splice@2#0 (Call (Id foo) (Splice@1#0 (Id z))))))");

            const ParsedCodeSlot ThirdReplay = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, Stage2Quote->Tokens, Unit.Source, Stage2Quote->getSourceRange());
            ASSERT_TRUE(ThirdReplay.Succeeded);
            EXPECT_EQ(ast::dumpExpr(*ThirdReplay.Expression), "(Splice@2#0 (Call (Id foo) (Splice@1#0 (Id z))))");
        }

        // 2. Triple-nested splice '$$$(foo($$(bar($(z)))))' assigns absolute owners 3, 2, and 1 from outermost to innermost splice.
        {
            auto [Unit, Stage0Quote] = ParseTopQuote("quote[CodeKind.Expr] { quote[CodeKind.Expr] { quote[CodeKind.Expr] { $$$(foo($$(bar($(z))))) } } }");
            const ParsedCodeSlot FirstReplay = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, Stage0Quote->Tokens, Unit.Source, Stage0Quote->getSourceRange());
            ASSERT_TRUE(FirstReplay.Succeeded);
            const auto* Stage1Quote = ast::cast<ast::QuoteExpr>(FirstReplay.Expression);
            const ParsedCodeSlot SecondReplay = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, Stage1Quote->Tokens, Unit.Source, Stage1Quote->getSourceRange());
            ASSERT_TRUE(SecondReplay.Succeeded);
            const auto* Stage2Quote = ast::cast<ast::QuoteExpr>(SecondReplay.Expression);
            const ParsedCodeSlot ThirdReplay = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, Stage2Quote->Tokens, Unit.Source, Stage2Quote->getSourceRange());
            ASSERT_TRUE(ThirdReplay.Succeeded);
            EXPECT_EQ(ast::dumpExpr(*ThirdReplay.Expression), "(Splice@3#0 (Call (Id foo) (Splice@2#0 (Call (Id bar) (Splice@1#0 (Id z))))))");
        }

        // 3. Two-level embedded QuoteExpr keeps identical Level A owner 1 across both KindExpr '$(slotKind)' and replayed Tokens '$(v)'.
        {
            auto [Unit, Stage0Quote] = ParseTopQuote("quote[CodeKind.Expr] { quote[CodeKind.Expr] { $$(quote[$(slotKind)] { $$(m) + $(v) }) } }");
            const ParsedCodeSlot FirstReplay = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, Stage0Quote->Tokens, Unit.Source, Stage0Quote->getSourceRange());
            ASSERT_TRUE(FirstReplay.Succeeded);
            const auto* Stage1Quote = ast::cast<ast::QuoteExpr>(FirstReplay.Expression);

            const ParsedCodeSlot SecondReplay = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, Stage1Quote->Tokens, Unit.Source, Stage1Quote->getSourceRange());
            ASSERT_TRUE(SecondReplay.Succeeded);
            EXPECT_EQ(ast::dumpExpr(*SecondReplay.Expression), "(Splice@2#0 (Quote [(Splice@1#0 (Id slotKind))] (QSplice (Id m)) (QRaw PLUS) (QSubst (Splice@1#1 (Id v)))))");

            const auto* OuterSplice = ast::cast<ast::SpliceExpr>(SecondReplay.Expression);
            const auto* EmbeddedQuote = ast::cast<ast::QuoteExpr>(OuterSplice->Inner);
            const ParsedCodeSlot EmbeddedReplay = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, EmbeddedQuote->Tokens, Unit.Source, EmbeddedQuote->getSourceRange());
            ASSERT_TRUE(EmbeddedReplay.Succeeded);
            EXPECT_EQ(EmbeddedReplay.SubstitutionOwner, 3U);
            EXPECT_EQ(ast::dumpExpr(*EmbeddedReplay.Expression), "(Bin + (Splice@3#0 (Id m)) (Splice@1#1 (Id v)))");
        }

        // 4. Three-level embedded QuoteExpr keeps consistent owner 1 for both KindExpr '$(slotKind)' and replayed Tokens '$(v)', owner 2 for outer '$$(...)', and owner 4 for embedded '$$(m)'.
        {
            auto [Unit, LevelA] = ParseTopQuote("quote[CodeKind.Expr] { quote[CodeKind.Expr] { quote[CodeKind.Expr] { $$(quote[$(slotKind)] { $$(m) + $(v) }) } } }");
            const ParsedCodeSlot ReplayA = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, LevelA->Tokens, Unit.Source, LevelA->getSourceRange());
            ASSERT_TRUE(ReplayA.Succeeded);
            const auto* LevelB = ast::cast<ast::QuoteExpr>(ReplayA.Expression);

            const ParsedCodeSlot ReplayB = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, LevelB->Tokens, Unit.Source, LevelB->getSourceRange());
            ASSERT_TRUE(ReplayB.Succeeded);
            const auto* LevelC = ast::cast<ast::QuoteExpr>(ReplayB.Expression);

            const ParsedCodeSlot ReplayC = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, LevelC->Tokens, Unit.Source, LevelC->getSourceRange());
            ASSERT_TRUE(ReplayC.Succeeded);
            EXPECT_EQ(ast::dumpExpr(*ReplayC.Expression), "(Splice@2#0 (Quote [(Splice@1#0 (Id slotKind))] (QSplice (Id m)) (QRaw PLUS) (QSubst (Splice@1#1 (Id v)))))");

            const auto* OuterSplice = ast::cast<ast::SpliceExpr>(ReplayC.Expression);
            const auto* EmbeddedQuote = ast::cast<ast::QuoteExpr>(OuterSplice->Inner);
            const auto* KindSplice = ast::cast<ast::SpliceExpr>(EmbeddedQuote->KindExpr);
            const ParsedCodeSlot ReplayEmbedded = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, EmbeddedQuote->Tokens, Unit.Source, EmbeddedQuote->getSourceRange());
            ASSERT_TRUE(ReplayEmbedded.Succeeded);
            EXPECT_EQ(ast::dumpExpr(*ReplayEmbedded.Expression), "(Bin + (Splice@4#0 (Id m)) (Splice@1#1 (Id v)))");

            const auto* SumExpr = ast::cast<ast::BinaryExpr>(ReplayEmbedded.Expression);
            const auto* SpliceM = ast::cast<ast::SpliceExpr>(SumExpr->Left);
            const auto* SpliceV = ast::cast<ast::SpliceExpr>(SumExpr->Right);
            EXPECT_TRUE(OuterSplice->belongsToQuoteOwner(ReplayB.SubstitutionOwner));
            EXPECT_FALSE(OuterSplice->belongsToQuoteOwner(ReplayC.SubstitutionOwner));
            EXPECT_TRUE(KindSplice->belongsToQuoteOwner(ReplayA.SubstitutionOwner));
            EXPECT_TRUE(SpliceV->belongsToQuoteOwner(ReplayA.SubstitutionOwner));
            EXPECT_EQ(KindSplice->SubstitutionOwner, SpliceV->SubstitutionOwner);
            EXPECT_TRUE(SpliceM->belongsToQuoteOwner(ReplayEmbedded.SubstitutionOwner));
        }

        // 5. Four-level embedded QuoteExpr preserves distinct owners across all four outer layers and the embedded quote's own splices.
        {
            auto [Unit, LevelA] = ParseTopQuote("quote[CodeKind.Expr] { quote[CodeKind.Expr] { quote[CodeKind.Expr] { quote[CodeKind.Expr] { $$$(quote[$(kA)] { $$$(m) + $$(vB) + $(vA) }) } } } }");
            const ParsedCodeSlot ReplayA = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, LevelA->Tokens, Unit.Source, LevelA->getSourceRange());
            ASSERT_TRUE(ReplayA.Succeeded);
            const auto* LevelB = ast::cast<ast::QuoteExpr>(ReplayA.Expression);
            const ParsedCodeSlot ReplayB = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, LevelB->Tokens, Unit.Source, LevelB->getSourceRange());
            ASSERT_TRUE(ReplayB.Succeeded);
            const auto* LevelC = ast::cast<ast::QuoteExpr>(ReplayB.Expression);
            const ParsedCodeSlot ReplayC = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, LevelC->Tokens, Unit.Source, LevelC->getSourceRange());
            ASSERT_TRUE(ReplayC.Succeeded);
            const auto* LevelD = ast::cast<ast::QuoteExpr>(ReplayC.Expression);
            const ParsedCodeSlot ReplayD = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, LevelD->Tokens, Unit.Source, LevelD->getSourceRange());
            ASSERT_TRUE(ReplayD.Succeeded);
            EXPECT_EQ(ast::dumpExpr(*ReplayD.Expression), "(Splice@3#0 (Quote [(Splice@1#0 (Id kA))] (QSplice (Id m)) (QRaw PLUS) (QSubst (Splice@2#0 (Id vB))) (QRaw PLUS) (QSubst (Splice@1#1 (Id vA)))))");

            const auto* OuterSplice = ast::cast<ast::SpliceExpr>(ReplayD.Expression);
            const auto* EmbeddedQuote = ast::cast<ast::QuoteExpr>(OuterSplice->Inner);
            const ParsedCodeSlot ReplayEmbedded = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, EmbeddedQuote->Tokens, Unit.Source, EmbeddedQuote->getSourceRange());
            ASSERT_TRUE(ReplayEmbedded.Succeeded);
            EXPECT_EQ(ReplayEmbedded.SubstitutionOwner, 5U);
            EXPECT_EQ(ast::dumpExpr(*ReplayEmbedded.Expression), "(Bin + (Bin + (Splice@5#0 (Id m)) (Splice@2#0 (Id vB))) (Splice@1#1 (Id vA)))");
        }

        // 6. Sibling inner QuoteExprs at the same nesting depth receive distinct SubstitutionOwners while sharing the enclosing Level A owner for outer splices.
        {
            auto [Unit, LevelA] = ParseTopQuote("quote[CodeKind.Expr] { pair(quote[CodeKind.Expr] { $$(left) + $(shared1) }, quote[CodeKind.Expr] { $$(right) + $(shared2) }) }");
            const ParsedCodeSlot ReplayA = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, LevelA->Tokens, Unit.Source, LevelA->getSourceRange());
            ASSERT_TRUE(ReplayA.Succeeded);
            const auto* Call = ast::cast<ast::CallExpr>(ReplayA.Expression);
            ASSERT_EQ(Call->Args.size(), 2U);
            const auto* LeftQuote = ast::cast<ast::QuoteExpr>(Call->Args[0].Value);
            const auto* RightQuote = ast::cast<ast::QuoteExpr>(Call->Args[1].Value);

            const ParsedCodeSlot ReplayLeft = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, LeftQuote->Tokens, Unit.Source, LeftQuote->getSourceRange());
            ASSERT_TRUE(ReplayLeft.Succeeded);
            const ParsedCodeSlot ReplayRight = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, RightQuote->Tokens, Unit.Source, RightQuote->getSourceRange());
            ASSERT_TRUE(ReplayRight.Succeeded);
            EXPECT_NE(ReplayLeft.SubstitutionOwner, ReplayRight.SubstitutionOwner);
            EXPECT_EQ(ast::dumpExpr(*ReplayLeft.Expression), "(Bin + (Splice@2#0 (Id left)) (Splice@1#0 (Id shared1)))");
            EXPECT_EQ(ast::dumpExpr(*ReplayRight.Expression), "(Bin + (Splice@3#0 (Id right)) (Splice@1#1 (Id shared2)))");
        }

        // 7. Quote substitutions remain strictly distinct from stripped expansion-site splices ('$$(body);' and '$$(wrap($(arg)));') inside CodeKind.Stmt.
        {
            auto [Unit, LevelA] = ParseTopQuote("quote[CodeKind.Stmt] { comptime if ($(cond)) { $$(body); $$(wrap($(arg))); } }");
            const ParsedCodeSlot ReplayA = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Stmt, LevelA->Tokens, Unit.Source, LevelA->getSourceRange());
            ASSERT_TRUE(ReplayA.Succeeded);
            ASSERT_EQ(ReplayA.Statements.size(), 1U);
            EXPECT_EQ(ast::dumpStmt(*ReplayA.Statements[0]), "(ComptimeIf (Splice@1#0 (Id cond)) (Block (ExprStmt (Splice (Id body))) (ExprStmt (Splice (Call (Id wrap) (Splice@1#1 (Id arg)))))))");

            const auto* IfStmt = ast::cast<ast::ComptimeIfStmt>(ReplayA.Statements[0]);
            const auto* CondSplice = ast::cast<ast::SpliceExpr>(IfStmt->Condition);
            const auto* BodyBlock = IfStmt->ThenBranch.Block;
            ASSERT_NE(BodyBlock, nullptr);
            ASSERT_EQ(BodyBlock->Statements.size(), 2U);
            const auto* FirstSplice = ast::cast<ast::SpliceExpr>(ast::cast<ast::ExprStmt>(BodyBlock->Statements[0])->Expression);
            const auto* SecondSplice = ast::cast<ast::SpliceExpr>(ast::cast<ast::ExprStmt>(BodyBlock->Statements[1])->Expression);
            const auto* WrapCall = ast::cast<ast::CallExpr>(SecondSplice->Inner);
            const auto* ArgSplice = ast::cast<ast::SpliceExpr>(WrapCall->Args[0].Value);

            EXPECT_TRUE(CondSplice->belongsToQuoteOwner(ReplayA.SubstitutionOwner));
            EXPECT_FALSE(FirstSplice->isQuoteSubstitution());
            EXPECT_EQ(FirstSplice->SubstitutionOwner, ast::SpliceExpr::InvalidSubstitutionOwner);
            EXPECT_FALSE(FirstSplice->belongsToQuoteOwner(ReplayA.SubstitutionOwner));
            EXPECT_FALSE(SecondSplice->isQuoteSubstitution());
            EXPECT_EQ(SecondSplice->SubstitutionOwner, ast::SpliceExpr::InvalidSubstitutionOwner);
            EXPECT_TRUE(ArgSplice->belongsToQuoteOwner(ReplayA.SubstitutionOwner));
        }

        // 8. Nested outer splices embedded across LambdaParam, NamedType, PathPattern, and BinaryExpr preserve owners across 3 levels without mutating intermediate QuoteExprs.
        {
            auto [Unit, Stage0Quote] = ParseTopQuote("quote[CodeKind.Expr] { quote[CodeKind.Expr] { quote[CodeKind.Expr] { $$(lambda($(ps)..., x: $(T)) => match (x) { $(p) => x + $(v) }) } } }");
            const ParsedCodeSlot FirstReplay = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, Stage0Quote->Tokens, Unit.Source, Stage0Quote->getSourceRange());
            ASSERT_TRUE(FirstReplay.Succeeded);
            const auto* Stage1Quote = ast::cast<ast::QuoteExpr>(FirstReplay.Expression);
            const std::string BeforeStage1Dump = ast::dumpExpr(*Stage1Quote);

            const ParsedCodeSlot SecondReplay = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, Stage1Quote->Tokens, Unit.Source, Stage1Quote->getSourceRange());
            ASSERT_TRUE(SecondReplay.Succeeded);
            const auto* Stage2Quote = ast::cast<ast::QuoteExpr>(SecondReplay.Expression);
            const std::string BeforeStage2Dump = ast::dumpExpr(*Stage2Quote);

            const ParsedCodeSlot ThirdReplay = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, Stage2Quote->Tokens, Unit.Source, Stage2Quote->getSourceRange());
            ASSERT_TRUE(ThirdReplay.Succeeded);
            EXPECT_EQ(ast::dumpExpr(*ThirdReplay.Expression), "(Splice@2#0 (Lambda (Params (ParamSplice (Splice@1#0 (Id ps))) (x : (NamedType (Splice@1#1 (Id T))))) (MatchExpr (Id x) (Arm (PathPat (NamedType (Splice@1#2 (Id p)))) => (Bin + (Id x) (Splice@1#3 (Id v)))))))");
            EXPECT_EQ(ast::dumpExpr(*Stage1Quote), BeforeStage1Dump);
            EXPECT_EQ(ast::dumpExpr(*Stage2Quote), BeforeStage2Dump);
        }

        // 9. Nested outer splices inside PathPattern named rest bindings preserve owners across 3 levels without mutating intermediate QuoteExprs.
        {
            auto [Unit, Stage0Quote] = ParseTopQuote("quote[CodeKind.Expr] { quote[CodeKind.Expr] { quote[CodeKind.Expr] { $$(match (cmd) { Command.Invoke(const $(restName)...) => 1 }) } } }");
            const ParsedCodeSlot FirstReplay = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, Stage0Quote->Tokens, Unit.Source, Stage0Quote->getSourceRange());
            ASSERT_TRUE(FirstReplay.Succeeded);
            const auto* Stage1Quote = ast::cast<ast::QuoteExpr>(FirstReplay.Expression);
            const std::string BeforeReplayDump = ast::dumpExpr(*Stage1Quote);

            const ParsedCodeSlot SecondReplay = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, Stage1Quote->Tokens, Unit.Source, Stage1Quote->getSourceRange());
            ASSERT_TRUE(SecondReplay.Succeeded);
            const auto* Stage2Quote = ast::cast<ast::QuoteExpr>(SecondReplay.Expression);

            const ParsedCodeSlot ThirdReplay = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, Stage2Quote->Tokens, Unit.Source, Stage2Quote->getSourceRange());
            ASSERT_TRUE(ThirdReplay.Succeeded);
            EXPECT_EQ(ast::dumpExpr(*ThirdReplay.Expression), "(Splice@2#0 (MatchExpr (Id cmd) (Arm (PathPat (NamedType Command Invoke) (Args (Rest const (Splice@1#0 (Id restName))))) => (Int 1))))");
            EXPECT_EQ(ast::dumpExpr(*Stage1Quote), BeforeReplayDump);
        }
    }

    // Quote substitution owners remain isolated across direct splice-embedded quotes, repeated embedded replays, multi-stage declaration/statement slots, and synthetic non-substitution tokens.
    TEST_F(ParserTest, TracksSubstitutionOwnersAcrossMixedSlotsEmbeddedReplaysAndSyntheticTokens)
    {
        auto ParseTopQuote = [&](std::string QuoteSource) -> std::pair<ParsedUnit, const ast::QuoteExpr*>
        {
            ParsedUnit Unit = parseSource("const Q: i32 = " + std::move(QuoteSource) + ";");
            EXPECT_TRUE(Unit.Succeeded);
            EXPECT_TRUE(Diagnostics.diagnostics().empty());
            const auto* Var = ast::cast<ast::VarDecl>(Unit.Root->Items[0]);
            const auto* Quote = ast::cast<ast::QuoteExpr>(Var->Bindings[0].Init);
            return {std::move(Unit), Quote};
        };

        // 1. Direct QuoteExpr inside a stage-0 splice receives an independent owner when replayed, distinct from the outer quote's owner.
        {
            auto [Unit, OuterQuote] = ParseTopQuote("quote[CodeKind.Expr] { $(quote[CodeKind.Expr] { $(x) + 1 }) + $(y) }");
            const ParsedCodeSlot OuterReplay = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, OuterQuote->Tokens, Unit.Source, OuterQuote->getSourceRange());
            ASSERT_TRUE(OuterReplay.Succeeded);
            EXPECT_EQ(OuterReplay.SubstitutionOwner, 1U);
            const auto* Sum = ast::cast<ast::BinaryExpr>(OuterReplay.Expression);
            const auto* LeftSplice = ast::cast<ast::SpliceExpr>(Sum->Left);
            const auto* RightSplice = ast::cast<ast::SpliceExpr>(Sum->Right);
            EXPECT_TRUE(LeftSplice->belongsToQuoteOwner(OuterReplay.SubstitutionOwner));
            EXPECT_TRUE(RightSplice->belongsToQuoteOwner(OuterReplay.SubstitutionOwner));

            const auto* NestedQuote = ast::cast<ast::QuoteExpr>(LeftSplice->Inner);
            const ParsedCodeSlot NestedReplay = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, NestedQuote->Tokens, Unit.Source, NestedQuote->getSourceRange());
            ASSERT_TRUE(NestedReplay.Succeeded);
            EXPECT_EQ(NestedReplay.SubstitutionOwner, 2U);
            EXPECT_EQ(ast::dumpExpr(*NestedReplay.Expression), "(Bin + (Splice@2#0 (Id x)) (Int 1))");
        }

        // 2. Repeating replay of an embedded QuoteExpr extracted from a 3-layer quote allocates fresh owners for inner splices while keeping outer owner 1 unchanged.
        {
            auto [Unit, LevelA] = ParseTopQuote("quote[CodeKind.Expr] { quote[CodeKind.Expr] { quote[CodeKind.Expr] { $$(quote[$(slotKind)] { $$(m) + $(v) }) } } }");
            const ParsedCodeSlot ReplayA = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, LevelA->Tokens, Unit.Source, LevelA->getSourceRange());
            ASSERT_TRUE(ReplayA.Succeeded);
            const ParsedCodeSlot ReplayB = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, ast::cast<ast::QuoteExpr>(ReplayA.Expression)->Tokens, Unit.Source, LevelA->getSourceRange());
            ASSERT_TRUE(ReplayB.Succeeded);
            const ParsedCodeSlot ReplayC = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, ast::cast<ast::QuoteExpr>(ReplayB.Expression)->Tokens, Unit.Source, LevelA->getSourceRange());
            ASSERT_TRUE(ReplayC.Succeeded);
            const auto* EmbeddedQuote = ast::cast<ast::QuoteExpr>(ast::cast<ast::SpliceExpr>(ReplayC.Expression)->Inner);

            const ParsedCodeSlot FirstEmbedded = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, EmbeddedQuote->Tokens, Unit.Source, EmbeddedQuote->getSourceRange());
            ASSERT_TRUE(FirstEmbedded.Succeeded);
            const ParsedCodeSlot SecondEmbedded = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, EmbeddedQuote->Tokens, Unit.Source, EmbeddedQuote->getSourceRange());
            ASSERT_TRUE(SecondEmbedded.Succeeded);
            EXPECT_EQ(FirstEmbedded.SubstitutionOwner, 4U);
            EXPECT_EQ(SecondEmbedded.SubstitutionOwner, 5U);
            EXPECT_EQ(ast::dumpExpr(*FirstEmbedded.Expression), "(Bin + (Splice@4#0 (Id m)) (Splice@1#1 (Id v)))");
            EXPECT_EQ(ast::dumpExpr(*SecondEmbedded.Expression), "(Bin + (Splice@5#0 (Id m)) (Splice@1#1 (Id v)))");
        }

        // 3. Multi-stage replay into CodeKind.Decl preserves outer owner 1 on DeclName, return TypeNode, and return expression while assigning inner owner 2 on ParamList splice and statement splice.
        {
            auto [Unit, OuterQuote] = ParseTopQuote("quote[CodeKind.Expr] { quote[CodeKind.Decl] { func $(fnName)($$(params)...) -> $(RetT) { $$(body); return $(retVal); } } }");
            const ParsedCodeSlot OuterReplay = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, OuterQuote->Tokens, Unit.Source, OuterQuote->getSourceRange());
            ASSERT_TRUE(OuterReplay.Succeeded);
            const auto* InnerDeclQuote = ast::cast<ast::QuoteExpr>(OuterReplay.Expression);

            const ParsedCodeSlot DeclReplay = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Decl, InnerDeclQuote->Tokens, Unit.Source, InnerDeclQuote->getSourceRange());
            ASSERT_TRUE(DeclReplay.Succeeded);
            ASSERT_EQ(DeclReplay.Decls.size(), 1U);
            EXPECT_EQ(DeclReplay.SubstitutionOwner, 2U);
            EXPECT_EQ(ast::dumpDecl(*DeclReplay.Decls[0]), "(FuncDecl (Splice@1#0 (Id fnName)) (Params (ParamSplice (Splice@2#0 (Id params)))) -> (NamedType (Splice@1#1 (Id RetT))) (Block (ExprStmt (Splice@2#1 (Id body))) (Return (Splice@1#2 (Id retVal)))))");
        }

        // 4. Synthetic QuoteTokenKind::Substitution carrying a non-substitution SpliceExpr preserves InvalidSubstitutionOwner rather than fabricating ownership.
        {
            ast::ASTContext AstCtx;
            const core::SourceId SourceId = Sources.addSource("<synthetic-subst>", "$(x)");
            const core::SourceRange Span = core::SourceRange::fromByteOffsets(0, 4);
            auto* Ident = AstCtx.make<ast::IdentifierExpr>(AstCtx.internName("x"), Span);
            auto* PlainSplice = AstCtx.make<ast::SpliceExpr>(Ident, Span);
            ast::QuoteToken SubstToken;
            SubstToken.Kind = ast::QuoteTokenKind::Substitution;
            SubstToken.Span = Span;
            SubstToken.Splice = PlainSplice;

            Diagnostics.clear();
            const ParsedCodeSlot Slot = parseCodeSlot(Context, AstCtx, ast::CodeSlotKind::Expr, std::span<const ast::QuoteToken>(&SubstToken, 1), SourceId, Span);
            ASSERT_TRUE(Slot.Succeeded);
            EXPECT_EQ(Slot.SubstitutionOwner, 1U);
            const auto* ResultSplice = ast::dynCast<ast::SpliceExpr>(Slot.Expression);
            ASSERT_NE(ResultSplice, nullptr);
            EXPECT_FALSE(ResultSplice->isQuoteSubstitution());
            EXPECT_EQ(ResultSplice->SubstitutionOwner, ast::SpliceExpr::InvalidSubstitutionOwner);
            EXPECT_FALSE(ResultSplice->belongsToQuoteOwner(Slot.SubstitutionOwner));
            EXPECT_EQ(ast::dumpExpr(*ResultSplice), "(Splice (Id x))");
        }
    }

    // Physical adjacency rules reject whitespace or comments inside '!is', '!in', '$(...)', '${...}', and '$$(...)'.
    TEST_F(ParserTest, EnforcesPhysicalAdjacencyRules)
    {
        expectHasDiagnostic("const V: bool = a ! is T;", DiagnosticKind::ParserAdjacencyRequired);
        expectHasDiagnostic("const V: bool = a ! in xs;", DiagnosticKind::ParserAdjacencyRequired);
        expectHasDiagnostic("var $ (name): i32;", DiagnosticKind::ParserAdjacencyRequired);
        expectHasDiagnostic("comptime if (A) $ { var x: i32; }", DiagnosticKind::ParserAdjacencyRequired);
        expectHasDiagnostic("const Q: i32 = quote { $ (x) };", DiagnosticKind::ParserAdjacencyRequired);
        expectHasDiagnostic("const Q: i32 = quote { $ $(x) };", DiagnosticKind::ParserAdjacencyRequired);
        expectHasDiagnostic("const Q: i32 = quote { $$ (x) };", DiagnosticKind::ParserAdjacencyRequired);
    }

    // Declaration prefix validation rejects illegal modifier combinations, bodyless local functions, empty attributes, and chained comparisons.
    TEST_F(ParserTest, RejectsInvalidModifiersAndForbiddenGrammarConstructs)
    {
        expectHasDiagnostic("struct S { comptime var x: i32 = 1; }", DiagnosticKind::ParserInvalidModifier);
        expectHasDiagnostic("func f() -> void { public var x = 1; }", DiagnosticKind::ParserInvalidModifier);
        expectHasDiagnostic("func f() -> void { func g() -> void; }", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("static func top() -> void {}", DiagnosticKind::ParserInvalidModifier);
        expectHasDiagnostic("comptime attribute[target = MetaTarget.Field] bad;", DiagnosticKind::ParserInvalidModifier);
        expectHasDiagnostic("comptime decorator[target = MetaTarget.AnyFunc] bad() -> void {}", DiagnosticKind::ParserInvalidModifier);
        expectHasDiagnostic("public extend i32 {}", DiagnosticKind::ParserInvalidModifier);
        expectHasDiagnostic("interface I { public func f(self) -> void; }", DiagnosticKind::ParserInvalidModifier);
        expectHasDiagnostic("#[] func f() -> void {}", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("const V: bool = a == b == c;", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("struct S { func m(x: i32) -> void {} }", DiagnosticKind::ParserExpectedToken);
    }

    // Enum 'case' declarations outside type-member slots report invalid syntax and produce ErrorDecl rather than misreporting modifier errors or inserting EnumCaseDecl, while disallowed modifiers inside enum bodies still report invalid modifier.
    TEST_F(ParserTest, RejectsCaseDeclarationsOutsideTypeMemberSlots)
    {
        auto ExpectSlotRejectionWithoutEnumCase = [&](std::string Source)
        {
            SCOPED_TRACE(Source);
            ParsedUnit Unit = parseSource(std::move(Source));
            EXPECT_FALSE(Unit.Succeeded);
            bool FoundInvalidSyntax = false;
            bool FoundInvalidModifier = false;
            for (const core::Diagnostic& Entry : Diagnostics.diagnostics())
            {
                if (Entry.Kind == DiagnosticKind::ParserInvalidSyntax)
                {
                    FoundInvalidSyntax = true;
                }
                if (Entry.Kind == DiagnosticKind::ParserInvalidModifier)
                {
                    FoundInvalidModifier = true;
                }
            }
            EXPECT_TRUE(FoundInvalidSyntax);
            EXPECT_FALSE(FoundInvalidModifier);
            return Unit;
        };

        {
            const auto Unit = ExpectSlotRejectionWithoutEnumCase("case Foo;");
            ASSERT_NE(Unit.Root, nullptr);
            ASSERT_FALSE(Unit.Root->Items.empty());
            EXPECT_TRUE(ast::isa<ast::ErrorDecl>(Unit.Root->Items[0]));
        }
        {
            const auto Unit = ExpectSlotRejectionWithoutEnumCase("interface I { case Foo; }");
            ASSERT_NE(Unit.Root, nullptr);
            ASSERT_EQ(Unit.Root->Items.size(), 1U);
            const auto* InterfaceNode = ast::dynCast<ast::InterfaceDecl>(Unit.Root->Items[0]);
            ASSERT_NE(InterfaceNode, nullptr);
            for (const ast::Decl* Member : InterfaceNode->Members)
            {
                EXPECT_FALSE(ast::isa<ast::EnumCaseDecl>(Member));
            }
        }
        {
            const auto Unit = ExpectSlotRejectionWithoutEnumCase("func f() -> void { #[deprecated] case Foo; }");
            ASSERT_NE(Unit.Root, nullptr);
            ASSERT_EQ(Unit.Root->Items.size(), 1U);
            const auto* Fn = ast::dynCast<ast::FuncDecl>(Unit.Root->Items[0]);
            ASSERT_NE(Fn, nullptr);
            ASSERT_NE(Fn->Body, nullptr);
            ASSERT_FALSE(Fn->Body->Statements.empty());
            const auto* FirstDeclStmt = ast::dynCast<ast::DeclStmt>(Fn->Body->Statements[0]);
            ASSERT_NE(FirstDeclStmt, nullptr);
            EXPECT_TRUE(ast::isa<ast::ErrorDecl>(FirstDeclStmt->Declaration));
        }

        expectHasDiagnostic("enum E { public case Red; }", DiagnosticKind::ParserInvalidModifier);
        expectHasDiagnostic("enum E { @deco case Red; }", DiagnosticKind::ParserInvalidModifier);
    }

    // Unclosed delimiters report a related note pointing to the opening delimiter, and error recovery continues parsing subsequent valid declarations.
    TEST_F(ParserTest, ReportsUnclosedDelimitersAndRecoversAcrossDeclarations)
    {
        const auto Unclosed = parseSource("func f(a: i32 -> void {}");
        EXPECT_FALSE(Unclosed.Succeeded);
        bool FoundRelated = false;
        for (const core::Diagnostic& Entry : Diagnostics.diagnostics())
        {
            if (Entry.Kind == DiagnosticKind::ParserUnclosedDelimiter && !Entry.Related.empty() && Entry.Related[0].Kind == DiagnosticRelatedKind::UnmatchedOpeningDelimiter)
            {
                FoundRelated = true;
                break;
            }
        }
        EXPECT_TRUE(FoundRelated);

        const auto Recovered = parseSource("var : ; func ok() -> i32 { return 7; }");
        EXPECT_FALSE(Recovered.Succeeded);
        ASSERT_NE(Recovered.Root, nullptr);
        bool FoundOkFunc = false;
        for (const ast::Decl* Item : Recovered.Root->Items)
        {
            if (const auto* Fn = ast::dynCast<ast::FuncDecl>(Item))
            {
                if (Fn->Name.Kind == ast::DeclNameKind::Identifier && Recovered.Context.nameText(Fn->Name.Identifier) == "ok")
                {
                    FoundOkFunc = true;
                }
            }
        }
        EXPECT_TRUE(FoundOkFunc);
    }

    // Layer 1 preprocessing prunes directives including those inside quote bodies before Layer 2 parsing, synthetic directive tokens in parseCodeSlot are rejected, and excessively nested expressions, types, blocks, patterns, and if/comptime-if/match chains fail safely without crashing or hanging.
    TEST_F(ParserTest, EnforcesDirectiveBoundaryAndNestingLimitsSafely)
    {
        // Directives inside normal code and quote bodies are pruned by Layer 1 preprocessing before reaching the parser.
        {
            const std::string Dump = dumpSource("#if (true)\nconst Q: i32 = quote[CodeKind.Expr] { #if (false) 999 #else 42 #endif };\n#endif\n");
            EXPECT_EQ(Dump, "(TranslationUnit (VarDecl const (Bind Q : (NamedType i32) = (Quote [(Member (Id CodeKind) Expr)] (QRaw INTEGER_LITERAL 42)))))");
        }

        // Synthetic directive tokens injected into parseCodeSlot are rejected at the code-slot boundary.
        {
            ast::ASTContext AstCtx;
            const core::SourceId SourceId = Sources.addSource("<synthetic>", "#if");
            ast::QuoteToken DirectiveToken;
            DirectiveToken.Kind = ast::QuoteTokenKind::RawToken;
            DirectiveToken.Span = core::SourceRange::fromByteOffsets(0, 3);
            DirectiveToken.Raw.Kind = tokenizer::TokenKind::HashIf;
            DirectiveToken.Raw.Span = DirectiveToken.Span;
            Diagnostics.clear();
            const ParsedCodeSlot Slot = parseCodeSlot(Context, AstCtx, ast::CodeSlotKind::Expr, std::span<const ast::QuoteToken>(&DirectiveToken, 1), SourceId, DirectiveToken.Span);
            EXPECT_FALSE(Slot.Succeeded);
            EXPECT_EQ(Slot.SubstitutionOwner, ast::SpliceExpr::InvalidSubstitutionOwner);
            ASSERT_FALSE(Diagnostics.diagnostics().empty());
            EXPECT_EQ(Diagnostics.diagnostics()[0].Kind, DiagnosticKind::ParserUnexpectedToken);
        }

        std::string DeepExpr = "const V: i32 = ";
        DeepExpr.append(300, '(');
        DeepExpr.push_back('1');
        DeepExpr.append(300, ')');
        DeepExpr.push_back(';');
        expectHasDiagnostic(std::move(DeepExpr), DiagnosticKind::ParserNestingLimitExceeded);

        // Nested construction and forwarding must reach the same parser limit as ordinary grouping.
        for (const char* Prefix : {"new T(", "forward("})
        {
            std::string DeepCall = "const V = ";
            for (int Index = 0; Index < 300; ++Index)
            {
                DeepCall.append(Prefix);
            }
            DeepCall.push_back('1');
            DeepCall.append(300, ')');
            DeepCall.push_back(';');
            expectHasDiagnostic(std::move(DeepCall), DiagnosticKind::ParserNestingLimitExceeded);
        }

        std::string DeepType = "const T: ";
        DeepType.append(300, '*');
        DeepType.append("i32;");
        expectHasDiagnostic(std::move(DeepType), DiagnosticKind::ParserNestingLimitExceeded);

        std::string DeepBlocks = "func f() -> void ";
        DeepBlocks.append(300, '{');
        DeepBlocks.append(300, '}');
        expectHasDiagnostic(std::move(DeepBlocks), DiagnosticKind::ParserNestingLimitExceeded);

        std::string DeepPattern = "func f() -> void { match (x) { ";
        DeepPattern.append(300, '[');
        DeepPattern.push_back('_');
        DeepPattern.append(300, ']');
        DeepPattern.append(" => return; } }");
        expectHasDiagnostic(std::move(DeepPattern), DiagnosticKind::ParserNestingLimitExceeded);

        std::string DeepSpliceOrPattern = "func f() -> void { match (x) { ";
        for (int Index = 0; Index < 200; ++Index)
        {
            DeepSpliceOrPattern.append("[$(a) | ");
        }
        DeepSpliceOrPattern.push_back('_');
        DeepSpliceOrPattern.append(200, ']');
        DeepSpliceOrPattern.append(" => return; } }");
        expectHasDiagnostic(std::move(DeepSpliceOrPattern), DiagnosticKind::ParserNestingLimitExceeded);

        std::string DeepElseIf = "func f() -> void { if (a) {}";
        for (int Index = 0; Index < 200; ++Index)
        {
            DeepElseIf.append(" else if (a) {}");
        }
        DeepElseIf.append(" }");
        expectHasDiagnostic(std::move(DeepElseIf), DiagnosticKind::ParserNestingLimitExceeded);

        std::string DeepComptimeElseIfStmt = "func f() -> void { comptime if (a) {}";
        for (int Index = 0; Index < 200; ++Index)
        {
            DeepComptimeElseIfStmt.append(" else comptime if (a) {}");
        }
        DeepComptimeElseIfStmt.append(" }");
        expectHasDiagnostic(std::move(DeepComptimeElseIfStmt), DiagnosticKind::ParserNestingLimitExceeded);

        std::string DeepComptimeElseIfDecl = "comptime if (a) ${}";
        for (int Index = 0; Index < 200; ++Index)
        {
            DeepComptimeElseIfDecl.append(" else comptime if (a) ${}");
        }
        expectHasDiagnostic(std::move(DeepComptimeElseIfDecl), DiagnosticKind::ParserNestingLimitExceeded);

        std::string DeepNestedMatch = "func f() -> void { ";
        for (int Index = 0; Index < 200; ++Index)
        {
            DeepNestedMatch.append("match (x) { _ => ");
        }
        DeepNestedMatch.append("return;");
        DeepNestedMatch.append(200, '}');
        DeepNestedMatch.append(" }");
        expectHasDiagnostic(std::move(DeepNestedMatch), DiagnosticKind::ParserNestingLimitExceeded);
    }

    // AST visitors, RTTI-free isa/dynCast/cast helpers, and ASTArena string/array ownership work cleanly across node families.
    TEST_F(ParserTest, SupportsVisitorsCastingAndArenaOwnership)
    {
        const auto Unit = parseSource("const A: i32 = 1 + 2;\nfunc f() -> void { match (A) { 1 => return; } }\n");
        ASSERT_TRUE(Unit.Succeeded);
        ASSERT_NE(Unit.Root, nullptr);
        ASSERT_EQ(Unit.Root->Items.size(), 2U);

        struct CountingDeclVisitor final : public ast::DeclVisitor<CountingDeclVisitor, int>
        {
                int visitVarDecl(const ast::VarDecl&)
                {
                    return 1;
                }

                int visitFuncDecl(const ast::FuncDecl&)
                {
                    return 2;
                }

                int visitDirectImportDecl(const ast::DirectImportDecl&)
                {
                    return 0;
                }
                int visitFromImportDecl(const ast::FromImportDecl&)
                {
                    return 0;
                }
                int visitCompositeTypeDecl(const ast::CompositeTypeDecl&)
                {
                    return 0;
                }
                int visitEnumCaseDecl(const ast::EnumCaseDecl&)
                {
                    return 0;
                }
                int visitInterfaceDecl(const ast::InterfaceDecl&)
                {
                    return 0;
                }
                int visitTypeAliasDecl(const ast::TypeAliasDecl&)
                {
                    return 0;
                }
                int visitInterfaceAssocTypeDecl(const ast::InterfaceAssocTypeDecl&)
                {
                    return 0;
                }
                int visitAssocTypeBindingDecl(const ast::AssocTypeBindingDecl&)
                {
                    return 0;
                }
                int visitExtendDecl(const ast::ExtendDecl&)
                {
                    return 0;
                }
                int visitAttributeDecl(const ast::AttributeDecl&)
                {
                    return 0;
                }
                int visitDecoratorDecl(const ast::DecoratorDecl&)
                {
                    return 0;
                }
                int visitComptimeDeclIf(const ast::ComptimeDeclIf&)
                {
                    return 0;
                }
                int visitComptimeDeclMatch(const ast::ComptimeDeclMatch&)
                {
                    return 0;
                }
                int visitComptimeDeclFor(const ast::ComptimeDeclFor&)
                {
                    return 0;
                }
                int visitComptimeBlockDecl(const ast::ComptimeBlockDecl&)
                {
                    return 0;
                }
                int visitComptimeBreakDecl(const ast::ComptimeBreakDecl&)
                {
                    return 0;
                }
                int visitComptimeContinueDecl(const ast::ComptimeContinueDecl&)
                {
                    return 0;
                }
                int visitSpliceDecl(const ast::SpliceDecl&)
                {
                    return 0;
                }
                int visitErrorDecl(const ast::ErrorDecl&)
                {
                    return 0;
                }
        };

        CountingDeclVisitor Visitor;
        EXPECT_EQ(Visitor.visit(*Unit.Root->Items[0]), 1);
        EXPECT_EQ(Visitor.visit(*Unit.Root->Items[1]), 2);
        EXPECT_NE(ast::dynCast<ast::VarDecl>(Unit.Root->Items[0]), nullptr);
        EXPECT_EQ(ast::dynCast<ast::FuncDecl>(Unit.Root->Items[0]), nullptr);
        EXPECT_TRUE(ast::isa<ast::FuncDecl>(Unit.Root->Items[1]));
    }

    // Unclosed nested delimiters inside quote bodies stop at enclosing delimiters so subsequent top-level declarations are preserved, while genuinely stray closers still recover.
    TEST_F(ParserTest, PreservesFollowingTopLevelDeclsWhenQuoteHasUnclosedInnerDelimiter)
    {
        auto HasTopLevelFunc = [](const ParsedUnit& Unit, std::string_view Name) -> bool
        {
            if (Unit.Root == nullptr)
            {
                return false;
            }
            for (const ast::Decl* Item : Unit.Root->Items)
            {
                if (const auto* Fn = ast::dynCast<ast::FuncDecl>(Item))
                {
                    if (Fn->Name.Kind == ast::DeclNameKind::Identifier && Unit.Context.nameText(Fn->Name.Identifier) == Name)
                    {
                        return true;
                    }
                }
            }
            return false;
        };

        for (const char* Source : {
                 "const C: i32 = quote { (1 + 2 }; func b() -> void {}",
                 "const C: i32 = quote { [1, 2 }; func b() -> void {}",
                 "const C: i32 = quote { $$(1 + 2 }; func b() -> void {}",
                 "const C: i32 = quote { ([1 + 2 }; func b() -> void {}",
                 "func a() -> void { var c = quote { (1 + 2 }; } func b() -> void {}",
             })
        {
            SCOPED_TRACE(Source);
            const auto Unit = parseSource(Source);
            EXPECT_FALSE(Unit.Succeeded);
            bool FoundUnclosed = false;
            for (const core::Diagnostic& Entry : Diagnostics.diagnostics())
            {
                if (Entry.Kind == DiagnosticKind::ParserUnclosedDelimiter)
                {
                    FoundUnclosed = true;
                    break;
                }
            }
            EXPECT_TRUE(FoundUnclosed);
            EXPECT_TRUE(HasTopLevelFunc(Unit, "b"));
        }

        for (const char* Source : {
                 "const C: i32 = quote { ) 1 }; func b() -> void {}",
                 "const C: i32 = quote { ( ] ) }; func b() -> void {}",
             })
        {
            SCOPED_TRACE(Source);
            const auto Unit = parseSource(Source);
            EXPECT_FALSE(Unit.Succeeded);
            bool FoundUnexpected = false;
            for (const core::Diagnostic& Entry : Diagnostics.diagnostics())
            {
                if (Entry.Kind == DiagnosticKind::ParserUnexpectedToken)
                {
                    FoundUnexpected = true;
                    break;
                }
            }
            EXPECT_TRUE(FoundUnexpected);
            EXPECT_TRUE(HasTopLevelFunc(Unit, "b"));
        }
    }

    // Local declarations missing a trailing semicolon synchronize at statement boundaries so subsequent return, control-flow, block, and attributed declarations are not swallowed.
    TEST_F(ParserTest, PreservesFollowingStatementsWhenLocalDeclMissesSemicolon)
    {
        auto ParseSingleFuncBody = [&](std::string Source) -> std::pair<ParsedUnit, const ast::BlockStmt*>
        {
            ParsedUnit Unit = parseSource(std::move(Source));
            EXPECT_FALSE(Unit.Succeeded);
            bool FoundExpectedSemicolon = false;
            for (const core::Diagnostic& Entry : Diagnostics.diagnostics())
            {
                if (Entry.Kind == DiagnosticKind::ParserExpectedToken)
                {
                    FoundExpectedSemicolon = true;
                    break;
                }
            }
            EXPECT_TRUE(FoundExpectedSemicolon);
            if (Unit.Root == nullptr || Unit.Root->Items.empty())
            {
                return {std::move(Unit), nullptr};
            }
            const auto* Fn = ast::dynCast<ast::FuncDecl>(Unit.Root->Items[0]);
            return {std::move(Unit), Fn == nullptr ? nullptr : Fn->Body};
        };

        {
            auto [Unit, Body] = ParseSingleFuncBody("func f() -> i32 { var x = 1 return x; }");
            ASSERT_NE(Body, nullptr);
            ASSERT_EQ(Body->Statements.size(), 2U);
            EXPECT_TRUE(ast::isa<ast::DeclStmt>(Body->Statements[0]));
            EXPECT_TRUE(ast::isa<ast::ReturnStmt>(Body->Statements[1]));
        }
        {
            auto [Unit, Body] = ParseSingleFuncBody("func f() -> i32 { using T = i32 return 1; }");
            ASSERT_NE(Body, nullptr);
            ASSERT_EQ(Body->Statements.size(), 2U);
            EXPECT_TRUE(ast::isa<ast::DeclStmt>(Body->Statements[0]));
            EXPECT_TRUE(ast::isa<ast::ReturnStmt>(Body->Statements[1]));
        }
        {
            auto [Unit, Body] = ParseSingleFuncBody("func f() -> void { var x = 1 if (x == 1) { return; } }");
            ASSERT_NE(Body, nullptr);
            ASSERT_EQ(Body->Statements.size(), 2U);
            EXPECT_TRUE(ast::isa<ast::DeclStmt>(Body->Statements[0]));
            EXPECT_TRUE(ast::isa<ast::IfStmt>(Body->Statements[1]));
        }
        {
            auto [Unit, Body] = ParseSingleFuncBody("func f() -> void { var x = 1 { return; } }");
            ASSERT_NE(Body, nullptr);
            ASSERT_EQ(Body->Statements.size(), 2U);
            EXPECT_TRUE(ast::isa<ast::DeclStmt>(Body->Statements[0]));
            EXPECT_TRUE(ast::isa<ast::BlockStmt>(Body->Statements[1]));
        }
    }

    // Parser recursion limits and AST arena slab settings observe config.def environment overrides without breaking allocation.
    TEST_F(ParserTest, ObservesConfiguredRecursionLimitAndArenaSizing)
    {
        core::test::ScopedEnvironmentVariable RecursionLimit("INK_PARSER_MAX_RECURSION_DEPTH");
        core::test::ScopedEnvironmentVariable InitialSlab("INK_AST_ARENA_INITIAL_SLAB_BYTES");
        core::test::ScopedEnvironmentVariable MaxSlab("INK_AST_ARENA_MAX_SLAB_BYTES");
        core::test::ScopedEnvironmentVariable GrowthFactor("INK_AST_ARENA_SLAB_GROWTH_FACTOR");

        ASSERT_TRUE(RecursionLimit.set("4"));
        expectHasDiagnostic("const V: i32 = ((((1))));", DiagnosticKind::ParserNestingLimitExceeded);

        ASSERT_TRUE(RecursionLimit.set("32"));
        ASSERT_TRUE(InitialSlab.set("64"));
        ASSERT_TRUE(MaxSlab.set("128"));
        ASSERT_TRUE(GrowthFactor.set("0"));
        const ParsedUnit Unit = parseSource("const V: i32 = ((((1))));");
        EXPECT_TRUE(Unit.Succeeded);
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
    }

    // ASTArena preserves over-aligned pointer alignment across repeated allocations within reused slabs as well as across slab transitions without overlapping memory.
    TEST_F(ParserTest, AlignsOverAlignedAllocationsAcrossReusedAndNewArenaSlabs)
    {
        struct alignas(64) OverAligned64
        {
                std::uint64_t Words[8];
        };

        struct alignas(128) OverAligned128
        {
                std::uint64_t Words[16];
        };

        ast::ASTArena Arena;
        std::vector<OverAligned64*> Items64;
        std::vector<OverAligned128*> Items128;

        for (std::uint64_t Index = 0; Index < 64; ++Index)
        {
            const std::string_view Tag = Arena.allocateString("x");
            EXPECT_EQ(Tag, "x");

            OverAligned64* Item64 = Arena.allocate<OverAligned64>();
            ASSERT_NE(Item64, nullptr);
            EXPECT_EQ(reinterpret_cast<std::uintptr_t>(Item64) % alignof(OverAligned64), 0U);
            for (std::uint64_t WordIndex = 0; WordIndex < 8; ++WordIndex)
            {
                Item64->Words[WordIndex] = (Index << 8U) | WordIndex;
            }
            Items64.push_back(Item64);

            OverAligned128* Item128 = Arena.allocate<OverAligned128>();
            ASSERT_NE(Item128, nullptr);
            EXPECT_EQ(reinterpret_cast<std::uintptr_t>(Item128) % alignof(OverAligned128), 0U);
            for (std::uint64_t WordIndex = 0; WordIndex < 16; ++WordIndex)
            {
                Item128->Words[WordIndex] = 0xA500000000000000ULL | (Index << 8U) | WordIndex;
            }
            Items128.push_back(Item128);

            const OverAligned64 TemplateArray[2] = {{{Index, 1, 2, 3, 4, 5, 6, 7}}, {{Index + 100, 1, 2, 3, 4, 5, 6, 7}}};
            const std::span<OverAligned64> Copied = Arena.allocateArray(std::span<const OverAligned64>(TemplateArray));
            ASSERT_EQ(Copied.size(), 2U);
            EXPECT_EQ(reinterpret_cast<std::uintptr_t>(Copied.data()) % alignof(OverAligned64), 0U);

            void* RawNonPow2 = Arena.allocateRaw(17, 96);
            ASSERT_NE(RawNonPow2, nullptr);
            EXPECT_EQ(reinterpret_cast<std::uintptr_t>(RawNonPow2) % 128U, 0U);
        }

        for (std::uint64_t Index = 0; Index < Items64.size(); ++Index)
        {
            for (std::uint64_t WordIndex = 0; WordIndex < 8; ++WordIndex)
            {
                EXPECT_EQ(Items64[Index]->Words[WordIndex], (Index << 8U) | WordIndex);
            }
            for (std::uint64_t WordIndex = 0; WordIndex < 16; ++WordIndex)
            {
                EXPECT_EQ(Items128[Index]->Words[WordIndex], 0xA500000000000000ULL | (Index << 8U) | WordIndex);
            }
        }
    }
} // namespace ink::frontend::parser::test
