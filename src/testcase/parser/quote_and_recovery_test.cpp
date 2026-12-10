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

    // Multi-entry parseCodeSlot supports all 11 CodeKind grammar slots, preserves splice substitution indices, and strips one '$' per quote stage.
    TEST_F(ParserTest, ParsesAllElevenCodeSlotsFromQuoteTemplates)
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
            EXPECT_EQ(ast::dumpExpr(*Slot.Expression), "(Bin * (Splice#0 (Id a)) (TupleIdx (TupleIdx (Id t) 0) 1))");
        }
        // 2. CodeKind.Stmt including '${ ... }' passthrough without stripping '$'.
        {
            auto [Unit, Slot] = ParseQuoteFromExpr("quote[CodeKind.Stmt] { comptime if (C) ${ var $(n) = 1; } return x; }", ast::CodeSlotKind::Stmt);
            ASSERT_TRUE(Slot.Succeeded);
            ASSERT_EQ(Slot.Statements.size(), 2U);
            EXPECT_EQ(ast::dumpStmt(*Slot.Statements[0]), "(ComptimeIf (Id C) (SpliceBlock (DeclStmt (VarDecl var (Bind (Splice#0 (Id n)) = (Int 1))))))");
        }
        // 3. CodeKind.Decl (and verifies imports are rejected in CodeKind.Decl).
        {
            auto [Unit, Slot] = ParseQuoteFromExpr("quote[CodeKind.Decl] { func $(fnName)() -> void {} }", ast::CodeSlotKind::Decl);
            ASSERT_TRUE(Slot.Succeeded);
            ASSERT_EQ(Slot.Decls.size(), 1U);
            EXPECT_EQ(ast::dumpDecl(*Slot.Decls[0]), "(FuncDecl (Splice#0 (Id fnName)) (Params) -> (NamedType void) (Block))");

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
        // 6. CodeKind.MatchStmtArm
        {
            auto [Unit, Slot] = ParseQuoteFromExpr("quote[CodeKind.MatchStmtArm] { 1 => return 1; $(more); }", ast::CodeSlotKind::MatchStmtArm);
            ASSERT_TRUE(Slot.Succeeded);
            ASSERT_EQ(Slot.MatchStmtArms.size(), 2U);
            EXPECT_TRUE(Slot.MatchStmtArms[1].IsSplice);
        }
        // 7. CodeKind.ComptimeMatchStmtArm (covers splice block, SpliceDecl body, splice-led call statement, and splice arm with preparsed substitutions)
        {
            auto [Unit, Slot] = ParseQuoteFromExpr("quote[CodeKind.ComptimeMatchStmtArm] { 1 => ${ var a = 1; } 2 => $(bodyStmts); 3 => $(callee)(); $(more); }", ast::CodeSlotKind::ComptimeMatchStmtArm);
            ASSERT_TRUE(Slot.Succeeded);
            ASSERT_EQ(Slot.ComptimeMatchStmtArms.size(), 4U);
            EXPECT_EQ(Slot.ComptimeMatchStmtArms[0].BodyKind, ast::ComptimeMatchStmtBodyKind::SpliceBlock);
            EXPECT_TRUE(ast::isa<ast::SpliceBlockStmt>(Slot.ComptimeMatchStmtArms[0].Body));
            EXPECT_EQ(Slot.ComptimeMatchStmtArms[1].BodyKind, ast::ComptimeMatchStmtBodyKind::SpliceDecl);
            ASSERT_NE(Slot.ComptimeMatchStmtArms[1].BodySplice, nullptr);
            EXPECT_EQ(ast::dumpDecl(*Slot.ComptimeMatchStmtArms[1].BodySplice), "(SpliceDecl (Splice#0 (Id bodyStmts)))");
            EXPECT_EQ(Slot.ComptimeMatchStmtArms[2].BodyKind, ast::ComptimeMatchStmtBodyKind::Stmt);
            ASSERT_NE(Slot.ComptimeMatchStmtArms[2].Body, nullptr);
            EXPECT_EQ(ast::dumpStmt(*Slot.ComptimeMatchStmtArms[2].Body), "(ExprStmt (Call (Splice#1 (Id callee))))");
            EXPECT_TRUE(Slot.ComptimeMatchStmtArms[3].IsSplice);
            ASSERT_NE(Slot.ComptimeMatchStmtArms[3].Splice, nullptr);
            EXPECT_EQ(ast::dumpDecl(*Slot.ComptimeMatchStmtArms[3].Splice), "(SpliceDecl (Splice#2 (Id more)))");
        }
        // 8. CodeKind.MatchExprArm (both non-empty and empty 0-arm sequence)
        {
            auto [Unit, Slot] = ParseQuoteFromExpr("quote[CodeKind.MatchExprArm] { 1 => 10, $(extra), }", ast::CodeSlotKind::MatchExprArm);
            ASSERT_TRUE(Slot.Succeeded);
            ASSERT_EQ(Slot.MatchExprArms.size(), 2U);
            EXPECT_TRUE(Slot.MatchExprArms[1].IsSplice);

            auto [EmptyUnit, EmptySlot] = ParseQuoteFromExpr("quote[CodeKind.MatchExprArm] {}", ast::CodeSlotKind::MatchExprArm);
            ASSERT_TRUE(EmptySlot.Succeeded);
            EXPECT_TRUE(EmptySlot.MatchExprArms.empty());
        }
        // 9. CodeKind.DeclMatchArm
        {
            auto [Unit, Slot] = ParseQuoteFromExpr("quote[CodeKind.DeclMatchArm] { 1 => ${ var a: i32; } $(more); }", ast::CodeSlotKind::DeclMatchArm);
            ASSERT_TRUE(Slot.Succeeded);
            ASSERT_EQ(Slot.ComptimeDeclMatchArms.size(), 2U);
        }
        // 10. CodeKind.TypeMemberMatchArm
        {
            auto [Unit, Slot] = ParseQuoteFromExpr("quote[CodeKind.TypeMemberMatchArm] { 1 => ${ case A; } $(more); }", ast::CodeSlotKind::TypeMemberMatchArm);
            ASSERT_TRUE(Slot.Succeeded);
            ASSERT_EQ(Slot.ComptimeDeclMatchArms.size(), 2U);
        }
        // 11. CodeKind.InterfaceMatchArm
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
            EXPECT_EQ(ast::dumpExpr(*InnerQuote->Tokens[2].Splice), "(Splice#0 (Id y))");
            EXPECT_EQ(InnerQuote->Tokens[4].Kind, ast::QuoteTokenKind::Splice);
            EXPECT_EQ(ast::dumpExpr(*InnerQuote->Tokens[4].Splice), "(Splice#1 (Id z))");
            EXPECT_EQ(ast::dumpExpr(*InnerQuote), "(Quote [(Member (Id CodeKind) Expr)] (QSplice (Id x)) (QRaw PLUS) (QSubst (Splice#0 (Id y))) (QRaw PLUS) (QSplice (Splice#1 (Id z))))");
        }
    }

    // Consecutive multi-stage parseCodeSlot replays preserve distinct relative SubstitutionStage depths across two-level, outer-only, and three-level nested quotes without index collisions.
    TEST_F(ParserTest, PreservesSubstitutionStagesAcrossConsecutiveNestedQuoteReplays)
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

        // Two-level replay: inner '$$(x)' gets stage 0 #0, outer '$(y)' advances to stage 1 #0, and '$$($(z))' keeps outer splice stage 0 #1 around inner stage 0 #1.
        {
            auto [Unit, OuterQuote] = ParseTopQuote("quote[CodeKind.Expr] { quote[CodeKind.Expr] { $$(x) + $(y) + $$($(z)) } }");
            const ParsedCodeSlot FirstReplay = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, OuterQuote->Tokens, Unit.Source, OuterQuote->getSourceRange());
            ASSERT_TRUE(FirstReplay.Succeeded);
            const auto* InnerQuote = ast::dynCast<ast::QuoteExpr>(FirstReplay.Expression);
            ASSERT_NE(InnerQuote, nullptr);

            const ParsedCodeSlot SecondReplay = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, InnerQuote->Tokens, Unit.Source, InnerQuote->getSourceRange());
            ASSERT_TRUE(SecondReplay.Succeeded);
            EXPECT_EQ(ast::dumpExpr(*SecondReplay.Expression), "(Bin + (Bin + (Splice#0 (Id x)) (Splice^1#0 (Id y))) (Splice#1 (Splice#1 (Id z))))");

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

            EXPECT_EQ(SpliceX->SubstitutionStage, 0U);
            EXPECT_EQ(SpliceX->SubstitutionIndex, 0U);
            EXPECT_EQ(SpliceY->SubstitutionStage, 1U);
            EXPECT_EQ(SpliceY->SubstitutionIndex, 0U);
            EXPECT_EQ(SpliceOuterZ->SubstitutionStage, 0U);
            EXPECT_EQ(SpliceOuterZ->SubstitutionIndex, 1U);
            EXPECT_EQ(SpliceInnerZ->SubstitutionStage, 0U);
            EXPECT_EQ(SpliceInnerZ->SubstitutionIndex, 1U);
        }

        // Two-level replay with only an outer-stage splice distinguishes '(Splice^1#0 (Id y))' from a current-stage '(Splice#0 (Id y))'.
        {
            auto [Unit, OuterQuote] = ParseTopQuote("quote[CodeKind.Expr] { quote[CodeKind.Expr] { $(y) } }");
            const ParsedCodeSlot FirstReplay = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, OuterQuote->Tokens, Unit.Source, OuterQuote->getSourceRange());
            ASSERT_TRUE(FirstReplay.Succeeded);
            const auto* InnerQuote = ast::dynCast<ast::QuoteExpr>(FirstReplay.Expression);
            ASSERT_NE(InnerQuote, nullptr);

            const ParsedCodeSlot SecondReplay = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, InnerQuote->Tokens, Unit.Source, InnerQuote->getSourceRange());
            ASSERT_TRUE(SecondReplay.Succeeded);
            EXPECT_EQ(ast::dumpExpr(*SecondReplay.Expression), "(Splice^1#0 (Id y))");
            const auto* SpliceY = ast::dynCast<ast::SpliceExpr>(SecondReplay.Expression);
            ASSERT_NE(SpliceY, nullptr);
            EXPECT_EQ(SpliceY->SubstitutionStage, 1U);
            EXPECT_EQ(SpliceY->SubstitutionIndex, 0U);
        }

        // Three-level replay distinguishes stage 0, stage 1, and stage 2 substitutions both inside intermediate QuoteTokens and in the final parsed expression, including nested splice arguments '$$$(foo($$(w), $(z)))'.
        {
            auto [Unit, Stage0Quote] = ParseTopQuote("quote[CodeKind.Expr] { quote[CodeKind.Expr] { quote[CodeKind.Expr] { $$$(a) + $$(b) + $(c) + $$$(foo($$(w), $(z))) } } }");
            const ParsedCodeSlot FirstReplay = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, Stage0Quote->Tokens, Unit.Source, Stage0Quote->getSourceRange());
            ASSERT_TRUE(FirstReplay.Succeeded);
            const auto* Stage1Quote = ast::dynCast<ast::QuoteExpr>(FirstReplay.Expression);
            ASSERT_NE(Stage1Quote, nullptr);

            const ParsedCodeSlot SecondReplay = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, Stage1Quote->Tokens, Unit.Source, Stage1Quote->getSourceRange());
            ASSERT_TRUE(SecondReplay.Succeeded);
            const auto* Stage2Quote = ast::dynCast<ast::QuoteExpr>(SecondReplay.Expression);
            ASSERT_NE(Stage2Quote, nullptr);
            EXPECT_EQ(ast::dumpExpr(*Stage2Quote), "(Quote [(Member (Id CodeKind) Expr)] (QSplice (Id a)) (QRaw PLUS) (QSubst (Splice#0 (Id b))) (QRaw PLUS) (QSubst (Splice^1#0 (Id c))) (QRaw PLUS) (QSplice (Call (Id foo) (Splice#1 (Id w)) (Splice^1#1 (Id z)))))");

            const ParsedCodeSlot ThirdReplay = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, Stage2Quote->Tokens, Unit.Source, Stage2Quote->getSourceRange());
            ASSERT_TRUE(ThirdReplay.Succeeded);
            EXPECT_EQ(ast::dumpExpr(*ThirdReplay.Expression), "(Bin + (Bin + (Bin + (Splice#0 (Id a)) (Splice^1#0 (Id b))) (Splice^2#0 (Id c))) (Splice#1 (Call (Id foo) (Splice#1 (Id w)) (Splice^1#1 (Id z)))))");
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
            ASSERT_FALSE(Diagnostics.diagnostics().empty());
            EXPECT_EQ(Diagnostics.diagnostics()[0].Kind, DiagnosticKind::ParserUnexpectedToken);
        }

        std::string DeepExpr = "const V: i32 = ";
        DeepExpr.append(300, '(');
        DeepExpr.push_back('1');
        DeepExpr.append(300, ')');
        DeepExpr.push_back(';');
        expectHasDiagnostic(std::move(DeepExpr), DiagnosticKind::ParserNestingLimitExceeded);

        std::string DeepType = "const T: ";
        DeepType.append(300, '?');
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
        const auto Unit = parseSource("const A: ?i32 = 1 + 2;\nfunc f() -> void { match (A) { 1 => return; } }\n");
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
} // namespace ink::frontend::parser::test
