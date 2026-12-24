#include "../core/support/environment_test_support.h"
#include "ink/core/diagnostic/diagnostic_formatter.h"
#include "ink/frontend/parser/token_cursor.h"
#include "parser_test_support.h"

#include <algorithm>
#include <limits>
#include <type_traits>
#include <vector>

namespace ink::frontend::parser::test
{
    // QuoteExpr collects balanced token trees, parses current-stage $(Expr) and $#(Expr) placeholders, preserves ${...}, and tracks multi-stage $$+(...) and $$+#(...) escapes.
    TEST_F(ParserTest, ParsesQuoteTokenTreesAndMultiStageDynamicIdentEscapes)
    {
        const std::string Dump = dumpExprSource("quote[CodeKind.Expr] { $(lhs) + $#(name) + $$(inner) + $$#(dynInner) + $$$#(deepDyn) + ${ var x = 1; } + [1, (2)] }");
        EXPECT_EQ(Dump, "(Quote [(Member (Id CodeKind) Expr)] (QSplice (Id lhs)) (QRaw PLUS) (QDynIdent (Id name)) (QRaw PLUS) (QEscaped 2 (QRaw IDENTIFIER inner)) (QRaw PLUS) (QEscapedDyn 2 (QRaw IDENTIFIER dynInner)) (QRaw PLUS) (QEscapedDyn 3 (QRaw IDENTIFIER deepDyn)) (QRaw PLUS) (QSpliceBrace (QRaw KW_VAR) (QRaw IDENTIFIER x) (QRaw ASSIGN) (QRaw INTEGER_LITERAL 1) (QRaw SEMICOLON)) (QRaw PLUS) (QGroup [] (QRaw INTEGER_LITERAL 1) (QRaw COMMA) (QGroup () (QRaw INTEGER_LITERAL 2))))");
    }

    // Multi-entry parseCodeSlot supports all 9 CodeKind grammar slots including empty TemplateParam and Base slots, shares SubstitutionIndex across $(...) and $#(...), and strips one '$' per quote stage.
    TEST_F(ParserTest, ParsesAllNineCodeSlotsFromQuoteTemplates)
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

        // 1. CodeKind.Expr sharing SubstitutionIndex across interleaved $(a) and $#(b).
        {
            auto [Unit, Slot] = ParseQuoteFromExpr("quote[CodeKind.Expr] { $(a)->$#(b) + $(c) }", ast::CodeSlotKind::Expr);
            ASSERT_TRUE(Slot.Succeeded);
            EXPECT_EQ(ast::dumpExpr(*Slot.Expression), "(Bin + (ArrowMember (Splice@1#0 (Id a)) (DynIdent@1#1 (Id b))) (Splice@1#2 (Id c)))");
        }
        // 2. CodeKind.Stmt including '${ ... }' passthrough, SplicePackStmt, and DynamicIdent labels.
        {
            auto [Unit, Slot] = ParseQuoteFromExpr("quote[CodeKind.Stmt] { comptime if (C) ${ var $#(n) = 1; } $(xs)...; return x; }", ast::CodeSlotKind::Stmt);
            ASSERT_TRUE(Slot.Succeeded);
            ASSERT_EQ(Slot.Statements.size(), 3U);
            EXPECT_EQ(ast::dumpStmt(*Slot.Statements[0]), "(ComptimeIf (Id C) (SpliceBlock (DeclStmt (VarDecl var (Bind (DynIdent@1#0 (Id n)) = (Int 1))))))");
            EXPECT_EQ(ast::dumpStmt(*Slot.Statements[1]), "(SplicePackStmt (Splice@1#1 (Id xs)))");
        }
        // 3. CodeKind.Decl (and verifies imports are rejected in CodeKind.Decl).
        {
            auto [Unit, Slot] = ParseQuoteFromExpr("quote[CodeKind.Decl] { func $#(fnName)($(single), $(many)...) -> void {} }", ast::CodeSlotKind::Decl);
            ASSERT_TRUE(Slot.Succeeded);
            ASSERT_EQ(Slot.Decls.size(), 1U);
            EXPECT_EQ(ast::dumpDecl(*Slot.Decls[0]), "(FuncDecl (DynIdent@1#0 (Id fnName)) (Params (ParamSplice (Splice@1#1 (Id single))) (ParamSplicePack (Splice@1#2 (Id many)))) -> (NamedType void) (Block))");

            auto [BadUnit, BadSlot] = ParseQuoteFromExpr("quote[CodeKind.Decl] { import foo; }", ast::CodeSlotKind::Decl);
            EXPECT_FALSE(BadSlot.Succeeded);
        }
        // 4. CodeKind.TypeMember
        {
            auto [Unit, Slot] = ParseQuoteFromExpr("quote[CodeKind.TypeMember] { var x: i32; func M.I.m(&self) -> void {} }", ast::CodeSlotKind::TypeMember);
            ASSERT_TRUE(Slot.Succeeded);
            ASSERT_EQ(Slot.Decls.size(), 2U);
        }
        // 5. CodeKind.InterfaceMember
        {
            auto [Unit, Slot] = ParseQuoteFromExpr("quote[CodeKind.InterfaceMember] { func next(&self) -> i32; async func fetch(&self) -> Task[i32] { return await work(); } }", ast::CodeSlotKind::InterfaceMember);
            ASSERT_TRUE(Slot.Succeeded);
            ASSERT_EQ(Slot.Decls.size(), 2U);
        }
        // 6. CodeKind.Param (single $(p), pack $(ps)..., dynamic name, C variadic, empty, and errors)
        {
            auto [Unit, Slot] = ParseQuoteFromExpr("quote[CodeKind.Param] { a: i32, $#(dynName): &const string = \"x\", $(one), $(more)..., ... }", ast::CodeSlotKind::Param);
            ASSERT_TRUE(Slot.Succeeded);
            ASSERT_EQ(Slot.Params.Params.size(), 4U);
            ASSERT_NE(Slot.Params.Params[2].splice(), nullptr);
            EXPECT_FALSE(Slot.Params.Params[2].splice()->IsPackExpansion);
            ASSERT_NE(Slot.Params.Params[3].splice(), nullptr);
            EXPECT_TRUE(Slot.Params.Params[3].splice()->IsPackExpansion);
            EXPECT_TRUE(Slot.Params.HasCVariadic);
            EXPECT_EQ(ast::dumpParamList(Slot.Params), "(Params (Param a (NamedType i32)) (Param (DynIdent@1#0 (Id dynName)) (Reference const (NamedType string)) = (Str \"x\")) (ParamSplice (Splice@1#1 (Id one))) (ParamSplicePack (Splice@1#2 (Id more))) ...)");

            auto [EmptyUnit, EmptySlot] = ParseQuoteFromExpr("quote[CodeKind.Param] {}", ast::CodeSlotKind::Param);
            ASSERT_TRUE(EmptySlot.Succeeded);
            EXPECT_TRUE(EmptySlot.Params.Params.empty());

            auto [BareVarUnit, BareVarSlot] = ParseQuoteFromExpr("quote[CodeKind.Param] { ... }", ast::CodeSlotKind::Param);
            EXPECT_FALSE(BareVarSlot.Succeeded);
        }
        // 7. CodeKind.TemplateParam (non-empty with splices and explicitly allowed empty input)
        {
            auto [Unit, Slot] = ParseQuoteFromExpr("quote[CodeKind.TemplateParam] { $#(T): type, N: usize = 1, $(p), $(ps)..., }", ast::CodeSlotKind::TemplateParam);
            ASSERT_TRUE(Slot.Succeeded);
            ASSERT_EQ(Slot.TemplateParams.size(), 4U);
            ASSERT_NE(Slot.TemplateParams[0].normal(), nullptr);
            EXPECT_EQ(Slot.TemplateParams[0].normal()->Name.Kind, ast::DeclNameKind::DynamicIdent);
            ASSERT_NE(Slot.TemplateParams[2].splice(), nullptr);
            EXPECT_FALSE(Slot.TemplateParams[2].splice()->IsPackExpansion);
            ASSERT_NE(Slot.TemplateParams[3].splice(), nullptr);
            EXPECT_TRUE(Slot.TemplateParams[3].splice()->IsPackExpansion);

            auto [EmptyUnit, EmptySlot] = ParseQuoteFromExpr("quote[CodeKind.TemplateParam] {}", ast::CodeSlotKind::TemplateParam);
            ASSERT_TRUE(EmptySlot.Succeeded);
            EXPECT_TRUE(EmptySlot.TemplateParams.empty());
        }
        // 8. CodeKind.Type (including TypeHeadSegment splice)
        {
            auto [Unit, Slot] = ParseQuoteFromExpr("quote[CodeKind.Type] { *const $(BaseT)[i32].$#(Inner) }", ast::CodeSlotKind::Type);
            ASSERT_TRUE(Slot.Succeeded);
            ASSERT_NE(Slot.Type, nullptr);
            EXPECT_EQ(ast::dumpType(*Slot.Type), "(Pointer const (NamedType (Splice@1#0 (Id BaseT))[(Id i32)] (DynIdent@1#1 (Id Inner))))");
        }
        // 9. CodeKind.Base (non-empty with ComptimeBaseIf and explicitly allowed empty input)
        {
            auto [Unit, Slot] = ParseQuoteFromExpr("quote[CodeKind.Base] { Base, comptime if (C) ${ I1, I2..., } else Fallback, }", ast::CodeSlotKind::Base);
            ASSERT_TRUE(Slot.Succeeded);
            ASSERT_EQ(Slot.BaseItems.size(), 2U);
            EXPECT_NE(Slot.BaseItems[0].base(), nullptr);
            EXPECT_NE(Slot.BaseItems[1].comptimeIf(), nullptr);

            auto [EmptyUnit, EmptySlot] = ParseQuoteFromExpr("quote[CodeKind.Base] {}", ast::CodeSlotKind::Base);
            ASSERT_TRUE(EmptySlot.Succeeded);
            EXPECT_TRUE(EmptySlot.BaseItems.empty());
        }
    }

    // TokenCursor peekItem and peekAfterDeclName behave identically across direct token streams and quote replay for labels, named args, DynamicIdent, and rejecting $(x) in name positions.
    TEST_F(ParserTest, ParityBetweenDirectAndQuoteReplayLookahead)
    {
        auto ReplayStmt = [&](std::string Body) -> std::pair<ParsedUnit, ParsedCodeSlot>
        {
            ParsedUnit Unit = parseSource("const Q: i32 = quote[CodeKind.Stmt] { " + std::move(Body) + " };");
            EXPECT_TRUE(Unit.Succeeded);
            const auto* Quote = ast::cast<ast::QuoteExpr>(ast::cast<ast::VarDecl>(Unit.Root->Items[0])->Bindings[0].Init);
            Diagnostics.clear();
            ParsedCodeSlot Slot = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Stmt, Quote->Tokens, Unit.Source, Quote->getSourceRange());
            return {std::move(Unit), Slot};
        };

        // Positive parity: labeled loop and named argument with DynamicIdent.
        {
            const std::string StmtText = "$#(lbl): while (ok) { f($#(k) + 2, $#(xs)..., $#(k) = 1); break $#(lbl); }";
            const auto DirectUnit = parseSource("func f() -> void { " + StmtText + " }");
            ASSERT_TRUE(DirectUnit.Succeeded);
            const auto* DirectFn = ast::cast<ast::FuncDecl>(DirectUnit.Root->Items[0]);

            auto [QuoteUnit, ReplaySlot] = ReplayStmt(StmtText);
            ASSERT_TRUE(ReplaySlot.Succeeded);
            ASSERT_EQ(ReplaySlot.Statements.size(), 1U);
            const auto* DirectLabeled = ast::cast<ast::LabeledStmt>(DirectFn->Body->Statements[0]);
            const auto* ReplayLabeled = ast::cast<ast::LabeledStmt>(ReplaySlot.Statements[0]);
            EXPECT_EQ(DirectLabeled->Label.Kind, ast::DeclNameKind::DynamicIdent);
            EXPECT_EQ(ReplayLabeled->Label.Kind, ast::DeclNameKind::DynamicIdent);
            EXPECT_EQ(ReplayLabeled->Label.DynamicIdent->Substitution.Index, 0U);
        }

        // Negative parity: $(x) rejected as label and as named argument label in both direct and quote replay modes.
        expectHasDiagnostic("func f() -> void { $(lbl): while (ok) {} }", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("func f() -> void { call($(k) = 1); }", DiagnosticKind::ParserUnclosedDelimiter);
        {
            auto [Unit1, BadLabel] = ReplayStmt("$(lbl): while (ok) {}");
            EXPECT_FALSE(BadLabel.Succeeded);
            auto [Unit2, BadNamedArg] = ReplayStmt("call($(k) = 1);");
            EXPECT_FALSE(BadNamedArg.Succeeded);
        }
    }

    // Nested multi-stage quote replay preserves DynamicIdent and SpliceExpr owners and restores exact PrePruneOrdinals on escaped $$#(x) and $$$#(x) prefixes.
    TEST_F(ParserTest, RestoresPrePruneOrdinalsAndOwnersAcrossMultiStageEscapedQuotes)
    {
        // Measure the exact PrePruneOrdinal of the first '$' in '$$#(x)' and verify replay restores '$' at +1, '#' at +2, '(' at +3.
        const std::string Source = "const Q: i32 = quote[CodeKind.Expr] { quote[CodeKind.Expr] { $$#(x) + $(y) + $#(z) } };";
        const auto Lexed = frontend::test::tokenizeMemory(Context, Source);
        ASSERT_TRUE(Lexed.succeeded());
        std::uint32_t FirstEscapedDollarOrdinal = tokenizer::Token::InvalidPrePruneOrdinal;
        for (std::size_t Index = 0; Index + 3 < Lexed.tokens().size(); ++Index)
        {
            if (Lexed.tokens()[Index].is(tokenizer::TokenKind::Dollar) && Lexed.tokens()[Index + 1].is(tokenizer::TokenKind::Dollar) && Lexed.tokens()[Index + 2].is(tokenizer::TokenKind::Hash) && Lexed.tokens()[Index + 3].is(tokenizer::TokenKind::LParen))
            {
                FirstEscapedDollarOrdinal = Lexed.tokens()[Index].PrePruneOrdinal;
                break;
            }
        }
        ASSERT_NE(FirstEscapedDollarOrdinal, tokenizer::Token::InvalidPrePruneOrdinal);

        const auto Preprocessed = preprocessor::preprocess(Context, Lexed, PreprocessorEnv);
        ASSERT_TRUE(Preprocessed.succeeded());
        auto Unit = parse(Context, Preprocessed);
        ASSERT_TRUE(Unit.Succeeded);

        const auto* OuterQuote = ast::cast<ast::QuoteExpr>(ast::cast<ast::VarDecl>(Unit.Root->Items[0])->Bindings[0].Init);
        const ParsedCodeSlot Stage1 = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, OuterQuote->Tokens, Unit.Source, OuterQuote->getSourceRange());
        ASSERT_TRUE(Stage1.Succeeded);
        EXPECT_EQ(Stage1.SubstitutionOwner, 1U);

        const auto* InnerQuote = ast::cast<ast::QuoteExpr>(Stage1.Expression);
        ASSERT_EQ(InnerQuote->Tokens.size(), 5U);
        EXPECT_EQ(InnerQuote->Tokens[0].Kind, ast::QuoteTokenKind::DynamicIdent);
        ASSERT_NE(InnerQuote->Tokens[0].placeholder(), nullptr);
        EXPECT_EQ(InnerQuote->Tokens[0].placeholder()->PrePruneOrdinal, FirstEscapedDollarOrdinal + 1U);
        EXPECT_EQ(InnerQuote->Tokens[2].Kind, ast::QuoteTokenKind::Substitution);
        ASSERT_NE(InnerQuote->Tokens[2].placeholder(), nullptr);
        EXPECT_FALSE(InnerQuote->Tokens[2].placeholder()->IsDynamicIdent);
        EXPECT_EQ(InnerQuote->Tokens[4].Kind, ast::QuoteTokenKind::Substitution);
        ASSERT_NE(InnerQuote->Tokens[4].placeholder(), nullptr);
        EXPECT_TRUE(InnerQuote->Tokens[4].placeholder()->IsDynamicIdent);

        const ParsedCodeSlot Stage2 = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, InnerQuote->Tokens, Unit.Source, InnerQuote->getSourceRange());
        ASSERT_TRUE(Stage2.Succeeded);
        EXPECT_EQ(Stage2.SubstitutionOwner, 2U);
        EXPECT_EQ(ast::dumpExpr(*Stage2.Expression), "(Bin + (Bin + (DynIdent@2#0 (Id x)) (Splice@1#0 (Id y))) (DynIdent@1#1 (Id z)))");

        const auto* OuterAdd = ast::cast<ast::BinaryExpr>(Stage2.Expression);
        const auto* InnerAdd = ast::cast<ast::BinaryExpr>(OuterAdd->Left);
        const auto* ReplayedDynX = ast::cast<ast::DynamicIdentExpr>(InnerAdd->Left);
        EXPECT_EQ(ReplayedDynX->DollarTokenOrdinal, FirstEscapedDollarOrdinal + 1U);
        EXPECT_TRUE(ReplayedDynX->Substitution.belongsTo(Stage2.SubstitutionOwner));
        EXPECT_EQ(ReplayedDynX->Substitution.Index, 0U);

        const auto* ReplayedSpliceY = ast::cast<ast::SpliceExpr>(InnerAdd->Right);
        EXPECT_TRUE(ReplayedSpliceY->Substitution.belongsTo(Stage1.SubstitutionOwner));
        EXPECT_EQ(ReplayedSpliceY->Substitution.Index, 0U);

        const auto* ReplayedDynZ = ast::cast<ast::DynamicIdentExpr>(OuterAdd->Right);
        EXPECT_TRUE(ReplayedDynZ->Substitution.belongsTo(Stage1.SubstitutionOwner));
        EXPECT_EQ(ReplayedDynZ->Substitution.Index, 1U);

        // Verify sentinel fallback when OpenPrePruneOrdinal would overflow or collide with InvalidPrePruneOrdinal.
        const ast::QuoteToken InnerIdent = ast::QuoteToken::makeRaw(core::SourceRange::fromByteOffsets(4, 5), ast::QuoteRawToken{tokenizer::TokenKind::Identifier, 50U, Unit.Context.internName("x")});
        const ast::QuoteToken SyntheticEscaped = ast::QuoteToken::makeGroup(ast::QuoteTokenKind::EscapedSpliceGroup, core::SourceRange::fromByteOffsets(0, 6), ast::QuoteGroupPayload{std::span<const ast::QuoteToken>(&InnerIdent, 1), core::SourceRange::fromByteOffsets(0, 4), core::SourceRange::fromByteOffsets(5, 6), tokenizer::Token::InvalidPrePruneOrdinal - 1U, 99U, 2U, ast::QuoteDelimiterKind::Paren, true});
        const ParsedCodeSlot OverflowSlot = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, std::span<const ast::QuoteToken>(&SyntheticEscaped, 1), Unit.Source, core::SourceRange::fromByteOffsets(0, 6));
        ASSERT_TRUE(OverflowSlot.Succeeded);
        const auto* OverflowDyn = ast::cast<ast::DynamicIdentExpr>(OverflowSlot.Expression);
        EXPECT_EQ(OverflowDyn->DollarTokenOrdinal, tokenizer::Token::InvalidPrePruneOrdinal);
    }

    // Deeply nested expressions, types, statements, and declarations trigger ParserNestingLimitExceeded cleanly without stack overflow.
    TEST_F(ParserTest, EnforcesRecursionLimitsAcrossNestedConstructs)
    {
        std::string DeepParens = "const V: i32 = ";
        DeepParens.append(300, '(');
        DeepParens.append("1");
        DeepParens.append(300, ')');
        DeepParens.append(";");
        expectHasDiagnostic(std::move(DeepParens), DiagnosticKind::ParserNestingLimitExceeded);

        std::string DeepPointers = "const V: ";
        DeepPointers.append(300, '*');
        DeepPointers.append("i32;");
        expectHasDiagnostic(std::move(DeepPointers), DiagnosticKind::ParserNestingLimitExceeded);

        std::string DeepBlocks = "func f() -> void ";
        for (int Index = 0; Index < 300; ++Index)
        {
            DeepBlocks.append("{ ");
        }
        for (int Index = 0; Index < 300; ++Index)
        {
            DeepBlocks.append("} ");
        }
        expectHasDiagnostic(std::move(DeepBlocks), DiagnosticKind::ParserNestingLimitExceeded);

        std::string DeepNestedSwitch = "func f() -> void { ";
        for (int Index = 0; Index < 200; ++Index)
        {
            DeepNestedSwitch.append("switch (x) { default: { ");
        }
        DeepNestedSwitch.append("return;");
        for (int Index = 0; Index < 200; ++Index)
        {
            DeepNestedSwitch.append("} } ");
        }
        DeepNestedSwitch.append("}");
        expectHasDiagnostic(std::move(DeepNestedSwitch), DiagnosticKind::ParserNestingLimitExceeded);
    }

    // Orelse charges the recursion budget on each right operand, including replay and explicitly raised limits.
    TEST_F(ParserTest, EnforcesOrElseRecursionLimitInDirectAndReplay)
    {
        constexpr int Count = 10000;
        std::string Chain;
        for (int Index = 0; Index < Count; ++Index)
        {
            Chain.append("x orelse ");
        }
        Chain.append("z");
        expectHasDiagnostic("const V: T = " + Chain + ";", DiagnosticKind::ParserNestingLimitExceeded);

        const auto Unit = parseSource("const Q: T = quote { " + Chain + " };");
        ASSERT_TRUE(Unit.Succeeded);
        const auto* Quote = ast::cast<ast::QuoteExpr>(ast::cast<ast::VarDecl>(Unit.Root->Items[0])->Bindings[0].Init);
        ast::ASTContext Replay;
        EXPECT_FALSE(parseCodeSlot(Context, Replay, ast::CodeSlotKind::Expr, Quote->Tokens, Unit.Source, Quote->getSourceRange()).Succeeded);
        ASSERT_FALSE(Diagnostics.diagnostics().empty());
        EXPECT_EQ(Diagnostics.diagnostics().front().Kind, DiagnosticKind::ParserNestingLimitExceeded);

        Diagnostics.clear();
        auto Limits = Context.limits();
        Limits.ParserMaxRecursionDepth = Count + 10;
        FrontendContext Raised(Sources, DiagnosticEngine, Limits);
        const auto Slot = parseCodeSlot(Raised, Replay, ast::CodeSlotKind::Expr, Quote->Tokens, Unit.Source, Quote->getSourceRange());
        ASSERT_TRUE(Slot.Succeeded);
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
        const auto Dump = ast::dumpExpr(*Slot.Expression);
        EXPECT_TRUE(Dump.starts_with("(Bin orelse (Id x) (Bin orelse (Id x) "));
        EXPECT_TRUE(Dump.ends_with("(Id z)" + std::string(Count, ')')));
    }

    // Required attribute, option and enum variant lists accept trailing commas but reject empty syntax in both entry points.
    TEST_F(ParserTest, RejectsEmptyRequiredListsInDirectAndReplay)
    {
        for (const std::string Source : {"#[] func f() -> T;", "attribute[] A;", "decorator[] D(x: T) -> T {}", "enum E { case; }"})
        {
            SCOPED_TRACE(Source);
            expectHasDiagnostic(Source, DiagnosticKind::ParserInvalidSyntax);
            const auto Unit = parseSource("const Q: T = quote { " + Source + " };");
            ASSERT_TRUE(Unit.Succeeded);
            const auto* Quote = ast::cast<ast::QuoteExpr>(ast::cast<ast::VarDecl>(Unit.Root->Items[0])->Bindings[0].Init);
            ast::ASTContext Replay;
            EXPECT_FALSE(parseCodeSlot(Context, Replay, ast::CodeSlotKind::Decl, Quote->Tokens, Unit.Source, Quote->getSourceRange()).Succeeded);
            ASSERT_EQ(Diagnostics.diagnostics().size(), 1U);
            EXPECT_EQ(Diagnostics.diagnostics().front().Kind, DiagnosticKind::ParserInvalidSyntax);
        }
        EXPECT_TRUE(parseSource("#[a,] func f() -> T; attribute[target = A,] A; decorator[target = A,] D(x: T) -> T {} enum E { case X,; }").Succeeded);
    }

    // Replayed placeholders borrow the original expression and replay tokens keep distinct spellings even with no locations.
    TEST_F(ParserTest, PreservesReplayStorageAndTokenIdentity)
    {
        const auto Unit = parseSource("const Q: T = quote { $(x) };");
        ASSERT_TRUE(Unit.Succeeded);
        const auto* Quote = ast::cast<ast::QuoteExpr>(ast::cast<ast::VarDecl>(Unit.Root->Items[0])->Bindings[0].Init);
        ASSERT_EQ(Quote->Tokens.size(), 1U);
        {
            ast::ASTContext Replay;
            const auto Slot = parseCodeSlot(Context, Replay, ast::CodeSlotKind::Expr, Quote->Tokens, Unit.Source, Quote->getSourceRange());
            ASSERT_TRUE(Slot.Succeeded);
            ASSERT_NE(Quote->Tokens.front().placeholder(), nullptr);
            EXPECT_EQ(ast::cast<ast::SpliceExpr>(Slot.Expression)->Inner, Quote->Tokens.front().placeholder()->Splice);
        }
        EXPECT_EQ(ast::dumpExpr(*Quote), "(Quote (QSplice (Id x)))");

        const ast::QuoteToken Numbers[2] = {
            ast::QuoteToken::makeRaw({}, ast::QuoteRawToken{tokenizer::TokenKind::IntegerLiteral, tokenizer::Token::InvalidPrePruneOrdinal, ast::QuoteNumericPayload{core::NumericBase::Decimal, "11"}}),
            ast::QuoteToken::makeRaw({}, ast::QuoteRawToken{tokenizer::TokenKind::IntegerLiteral, tokenizer::Token::InvalidPrePruneOrdinal, ast::QuoteNumericPayload{core::NumericBase::Decimal, "22"}}),
        };
        auto ReplayCursor = TokenCursor::fromQuoteTokens(Numbers, {}, 1U);
        EXPECT_EQ(ReplayCursor.currentRaw(), "11");
        const auto& First = ReplayCursor.advance();
        EXPECT_EQ(ReplayCursor.currentRaw(), "22");
        EXPECT_EQ(ReplayCursor.previousRaw(), "11");
        EXPECT_NE(&First, &ReplayCursor.advance());
        EXPECT_EQ(ReplayCursor.previousRaw(), "22");
        EXPECT_TRUE(ReplayCursor.atEnd());
    }

    // Only the cursor can end a replay. Reject embedded EOF and unpruned directives before allocating a substitution owner, even inside groups.
    TEST_F(ParserTest, RejectsEmbeddedEndOfFileAndDirectivesInReplay)
    {
        const auto Source = Sources.tryAddSource("replay.ink", " return");
        ASSERT_TRUE(Source);
        ast::ASTContext Replay;
        ast::QuoteToken Items[2] = {
            ast::QuoteToken::makeRaw(core::SourceRange::fromByteOffsets(0, 1), ast::QuoteRawToken{tokenizer::TokenKind::EndOfFile}),
            ast::QuoteToken::makeRaw(core::SourceRange::fromByteOffsets(1, 7), ast::QuoteRawToken{tokenizer::TokenKind::KwReturn}),
        };
        auto ExpectRejected = [&](std::span<const ast::QuoteToken> Input)
        {
            Diagnostics.clear();
            const auto Slot = parseCodeSlot(Context, Replay, ast::CodeSlotKind::Stmt, Input, *Source);
            EXPECT_FALSE(Slot.Succeeded);
            EXPECT_EQ(Slot.Kind, ast::CodeSlotKind::Stmt);
            EXPECT_EQ(Slot.SubstitutionOwner, ast::QuoteSubstitution::InvalidOwner);
            ASSERT_EQ(Diagnostics.diagnostics().size(), 1U);
            EXPECT_EQ(Diagnostics.diagnostics()[0].Kind, DiagnosticKind::ParserUnexpectedToken);
            EXPECT_EQ(Diagnostics.diagnostics()[0].Source, *Source);
            EXPECT_EQ(Diagnostics.diagnostics()[0].Span, Items[0].Span);
        };
        for (const auto Kind : {tokenizer::TokenKind::EndOfFile, tokenizer::TokenKind::HashIf})
        {
            Items[0] = ast::QuoteToken::makeRaw(core::SourceRange::fromByteOffsets(0, 1), ast::QuoteRawToken{Kind});
            ExpectRejected(Items);
            for (const auto GroupKind : {ast::QuoteTokenKind::DelimitedGroup, ast::QuoteTokenKind::SpliceBraceGroup, ast::QuoteTokenKind::EscapedSpliceGroup})
            {
                const ast::QuoteToken Group = ast::QuoteToken::makeGroup(GroupKind, {}, ast::QuoteGroupPayload{Items, {}, {}, tokenizer::Token::InvalidPrePruneOrdinal, tokenizer::Token::InvalidPrePruneOrdinal, 2U, ast::QuoteDelimiterKind::Brace, false});
                ExpectRejected({&Group, 1});
            }
        }
        Diagnostics.clear();
        const auto Empty = parseCodeSlot(Context, Replay, ast::CodeSlotKind::Stmt, {}, *Source);
        EXPECT_TRUE(Empty.Succeeded);
        EXPECT_EQ(Empty.SubstitutionOwner, 1U);
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
    }

    // Bound hand-built quote trees before recursive grammar parsing. Empty sibling groups fit at the depth boundary and deep cursor expansion uses no host recursion.
    TEST_F(ParserTest, BoundsReplayGroupDepthAndExpandsDeepTreesIteratively)
    {
        const auto Unit = parseSource("const Q: T = quote { T[][] };");
        ASSERT_TRUE(Unit.Succeeded);
        const auto* Quote = ast::cast<ast::QuoteExpr>(ast::cast<ast::VarDecl>(Unit.Root->Items[0])->Bindings[0].Init);
        ast::ASTContext Replay;
        auto Limits = Context.limits();
        Limits.ParserMaxRecursionDepth = 1U;
        FrontendContext Tight(Sources, DiagnosticEngine, Limits);
        EXPECT_TRUE(parseCodeSlot(Tight, Replay, ast::CodeSlotKind::Type, Quote->Tokens, Unit.Source).Succeeded);
        EXPECT_TRUE(Diagnostics.diagnostics().empty());

        constexpr std::size_t Count = 10000;
        const auto Source = Sources.tryAddSource("deep.ink", std::string(Count, '(') + std::string(Count, ')'));
        ASSERT_TRUE(Source);
        std::vector<ast::QuoteToken> Groups(Count);
        for (std::size_t Index = 0; Index < Count; ++Index)
        {
            const std::span<const ast::QuoteToken> Children = Index + 1U < Count ? std::span<const ast::QuoteToken>(&Groups[Index + 1U], 1) : std::span<const ast::QuoteToken>{};
            Groups[Index] = ast::QuoteToken::makeGroup(ast::QuoteTokenKind::DelimitedGroup, {}, ast::QuoteGroupPayload{Children, core::SourceRange::fromByteOffsets(Index, Index + 1U), core::SourceRange::fromByteOffsets(2U * Count - 1U - Index, 2U * Count - Index), tokenizer::Token::InvalidPrePruneOrdinal, tokenizer::Token::InvalidPrePruneOrdinal, 0U, ast::QuoteDelimiterKind::Paren, false});
        }
        const auto Root = std::span(Groups).first(1);
        const auto Rejected = parseCodeSlot(Tight, Replay, ast::CodeSlotKind::Expr, Root, *Source);
        EXPECT_FALSE(Rejected.Succeeded);
        EXPECT_EQ(Rejected.SubstitutionOwner, ast::QuoteSubstitution::InvalidOwner);
        ASSERT_EQ(Diagnostics.diagnostics().size(), 1U);
        EXPECT_EQ(Diagnostics.diagnostics()[0].Kind, DiagnosticKind::ParserNestingLimitExceeded);
        EXPECT_EQ(Diagnostics.diagnostics()[0].Span, Groups[1].group()->OpenSpan);

        auto Cursor = TokenCursor::fromQuoteTokens(Root, {}, 1U);
        for (const auto& Group : Groups)
        {
            ASSERT_EQ(Cursor.advance().Span, Group.group()->OpenSpan);
        }
        for (std::size_t Index = Count; Index > 0; --Index)
        {
            ASSERT_EQ(Cursor.advance().Span, Groups[Index - 1U].group()->CloseSpan);
        }
        EXPECT_TRUE(Cursor.atEnd());
    }

    // Direct slices without an explicit EOF terminate at the last token's end without mutating borrowed references or wrapping lookahead.
    TEST_F(ParserTest, TerminatesPartialTokenSlicesWithoutCopying)
    {
        const auto Lexed = frontend::test::tokenizeMemory(Context, "abc def ghi");
        ASSERT_TRUE(Lexed.succeeded());
        TokenCursor Cursor(std::span(Lexed.tokens()).first(2), Lexed.source());
        EXPECT_FALSE(Cursor.previous().Span.isValid());
        EXPECT_TRUE(Cursor.previousRaw().empty());
        const auto& First = Cursor.advance();
        EXPECT_EQ(&First, &Lexed.tokens()[0]);
        EXPECT_EQ(Cursor.previousRaw(), "abc");
        EXPECT_EQ(Cursor.currentRaw(), "def");
        EXPECT_TRUE(Cursor.peek(std::numeric_limits<std::size_t>::max()).is(tokenizer::TokenKind::EndOfFile));
        EXPECT_EQ(&Cursor.advance(), &Lexed.tokens()[1]);
        EXPECT_TRUE(Cursor.atEnd());
        EXPECT_EQ(Cursor.peek().Span.getBegin(), Lexed.tokens()[1].Span.getEnd());
        EXPECT_EQ(Cursor.progressStamp(), 2U);
        EXPECT_TRUE(Cursor.advance().is(tokenizer::TokenKind::EndOfFile));
        EXPECT_EQ(Cursor.progressStamp(), 2U);
        EXPECT_EQ(First.Span, Lexed.tokens()[0].Span);
    }

    // A malformed modifier run yields one diagnostic and switch recovery skips nested braces while retaining following arms and statements.
    TEST_F(ParserTest, RecoversMalformedModifierRunsAndSwitchArms)
    {
        std::string Source = "func f() -> void { ";
        for (int Index = 0; Index < 10000; ++Index)
        {
            Source.append("async ");
        }
        Source.append("; switch (x) { bad { case 0: {} } case 1: {} default: {} } return; }");
        const auto Unit = parseSource(std::move(Source));
        EXPECT_FALSE(Unit.Succeeded);
        ASSERT_EQ(Diagnostics.diagnostics().size(), 2U);
        EXPECT_EQ(Diagnostics.diagnostics()[0].Kind, DiagnosticKind::ParserInvalidModifier);
        EXPECT_EQ(Diagnostics.diagnostics()[1].Kind, DiagnosticKind::ParserExpectedToken);
        const auto* Body = ast::cast<ast::FuncDecl>(Unit.Root->Items[0])->Body;
        ASSERT_NE(Body, nullptr);
        ASSERT_EQ(Body->Statements.size(), 3U);
        EXPECT_TRUE(ast::isa<ast::ErrorStmt>(Body->Statements[0]));
        EXPECT_EQ(ast::cast<ast::SwitchStmt>(Body->Statements[1])->Arms.size(), 2U);
        EXPECT_TRUE(ast::isa<ast::ReturnStmt>(Body->Statements[2]));
    }

    // Binary and mixed postfix chains are dumped in full, with escaped quote payloads retaining literal modes and control characters.
    TEST_F(ParserTest, DumpsDeepChainsAndEscapedQuoteLiterals)
    {
        constexpr int Count = 10000;
        std::string Postfix = "x";
        std::string Binary = "x";
        for (int Index = 0; Index < Count; ++Index)
        {
            Postfix.append(".f()[x]");
            Binary.append(" + x");
        }
        const auto PostfixDump = dumpExprSource(std::move(Postfix));
        EXPECT_TRUE(PostfixDump.starts_with("(Index (Call (Member "));
        EXPECT_TRUE(PostfixDump.ends_with(" f)) [(Id x)])"));
        EXPECT_EQ(std::ranges::count(PostfixDump, ')'), 4 * Count + 1);
        const auto BinaryDump = dumpExprSource(std::move(Binary));
        EXPECT_TRUE(BinaryDump.starts_with("(Bin + (Bin + "));
        EXPECT_EQ(std::ranges::count(BinaryDump, ')'), 2 * Count + 1);
        const auto QuoteDump = dumpExprSource(R"ink(quote { "a\n\"\\\x00" 'A' r"\n" r'B' })ink");
        constexpr std::string_view Expected = R"ink((Quote (QRaw STRING_LITERAL "a\n\"\\\x00") (QRaw CHAR_LITERAL 65) (QRaw STRING_LITERAL raw "\\n") (QRaw CHAR_LITERAL raw 66)))ink";
        EXPECT_EQ(QuoteDump, Expected);
    }

    // AST visitors, RTTI-free isa/dynCast/cast helpers, and ASTArena string/array ownership work cleanly across node families.
    TEST_F(ParserTest, SupportsVisitorsCastingAndArenaOwnership)
    {
        static_assert(!std::is_copy_assignable_v<ast::Expr>);
        static_assert(!std::is_copy_assignable_v<ast::Stmt>);
        static_assert(!std::is_copy_assignable_v<ast::Decl>);
        static_assert(!std::is_copy_assignable_v<ast::TypeNode>);

        const auto Unit = parseSource("const A: i32 = 1 + 2;\nfunc f() -> void { switch (A) { case 1: { return; } } }\n");
        ASSERT_TRUE(Unit.Succeeded);
        ASSERT_NE(Unit.Root, nullptr);
        ASSERT_EQ(Unit.Root->Items.size(), 2U);

        struct CountingDeclVisitor final : public ast::DeclVisitor<CountingDeclVisitor, int>
        {
                int visitVarDecl(const ast::VarDecl&) const
                {
                    return 1;
                }

                int visitFuncDecl(const ast::FuncDecl&) const
                {
                    return 2;
                }
        };

        struct BinaryExprCounter final : public ast::ExprVisitor<BinaryExprCounter, int>
        {
                int visitBinaryExpr(const ast::BinaryExpr&) const
                {
                    return 1;
                }
        };

        struct SwitchStmtDetector final : public ast::StmtVisitor<SwitchStmtDetector, bool>
        {
                bool visitSwitchStmt(const ast::SwitchStmt&) const
                {
                    return true;
                }
        };

        struct NamedTypeDetector final : public ast::TypeVisitor<NamedTypeDetector, bool>
        {
                bool visitNamedType(const ast::NamedType&) const
                {
                    return true;
                }
        };

        const CountingDeclVisitor ConstDeclVisitor;
        EXPECT_EQ(ConstDeclVisitor.visit(*Unit.Root->Items[0]), 1);
        EXPECT_EQ(ConstDeclVisitor.visit(*Unit.Root->Items[1]), 2);
        const auto* Var = ast::dynCast<ast::VarDecl>(Unit.Root->Items[0]);
        ASSERT_NE(Var, nullptr);
        EXPECT_EQ(ast::dynCast<ast::FuncDecl>(Unit.Root->Items[0]), nullptr);
        EXPECT_TRUE(ast::isa<ast::FuncDecl>(Unit.Root->Items[1]));
        const auto* Fn = ast::cast<ast::FuncDecl>(Unit.Root->Items[1]);
        ASSERT_FALSE(Var->Bindings.empty());
        ASSERT_NE(Var->Bindings[0].Init, nullptr);
        ASSERT_NE(Var->Bindings[0].Type, nullptr);
        EXPECT_EQ(BinaryExprCounter{}.visit(*Var->Bindings[0].Init), 1);
        EXPECT_TRUE(NamedTypeDetector{}.visit(*Var->Bindings[0].Type));
        ASSERT_NE(Fn->Body, nullptr);
        ASSERT_FALSE(Fn->Body->Statements.empty());
        EXPECT_TRUE(SwitchStmtDetector{}.visit(*Fn->Body->Statements[0]));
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
                 "const C: i32 = quote { $$#(1 + 2 }; func b() -> void {}",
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

    // Local declarations missing a trailing semicolon synchronize at statement boundaries so subsequent return, control-flow, and block statements are not swallowed.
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

    // Environment-derived limits affect only contexts created with resolved request limits, even when arena slabs are tiny.
    TEST_F(ParserTest, ObservesConfiguredRecursionLimitAndArenaSizing)
    {
        core::test::ScopedEnvironmentVariable RecursionLimit("INK_PARSER_MAX_RECURSION_DEPTH");
        core::test::ScopedEnvironmentVariable InitialSlab("INK_AST_ARENA_INITIAL_SLAB_BYTES");
        core::test::ScopedEnvironmentVariable MaxSlab("INK_AST_ARENA_MAX_SLAB_BYTES");
        core::test::ScopedEnvironmentVariable GrowthFactor("INK_AST_ARENA_SLAB_GROWTH_FACTOR");
        ASSERT_TRUE(RecursionLimit.set("4"));
        ASSERT_TRUE(InitialSlab.set("64"));
        ASSERT_TRUE(MaxSlab.set("128"));
        ASSERT_TRUE(GrowthFactor.set("0"));
        const auto Snapshot = core::ConfigEnvironmentSnapshot::captureCurrentEnvironment();
        ASSERT_TRUE(RecursionLimit.set("32"));
        const auto Resolved = core::resolveRequestConfig(Snapshot, {}, {});
        ASSERT_TRUE(Resolved.has_value());
        EXPECT_EQ(Resolved->Frontend.ParserMaxRecursionDepth, 4U);
        EXPECT_EQ(Resolved->Inputs.ParserMaxRecursionDepth.Source, core::ConfigValueSource::Environment);

        FrontendContext DefaultContext(Sources, DiagnosticEngine);
        EXPECT_EQ(DefaultContext.limits(), core::FrontendConfigLimits{});
        const auto Lexed = frontend::test::tokenizeMemory(DefaultContext, "const V: i32 = ((((1))));");
        ASSERT_TRUE(Lexed.succeeded());
        const auto Preprocessed = preprocessor::preprocess(DefaultContext, Lexed, PreprocessorEnv);
        ASSERT_TRUE(Preprocessed.succeeded());
        FrontendContext TightContext(Sources, DiagnosticEngine, Resolved->Frontend);
        EXPECT_FALSE(parse(TightContext, Preprocessed).Succeeded);
        ASSERT_FALSE(Diagnostics.diagnostics().empty());
        EXPECT_EQ(Diagnostics.diagnostics().front().Kind, DiagnosticKind::ParserNestingLimitExceeded);
        Diagnostics.clear();
        EXPECT_TRUE(parse(DefaultContext, Preprocessed).Succeeded);
        EXPECT_TRUE(Diagnostics.diagnostics().empty());
    }

    // Unrepresentable alignment and padded size are rejected without losing the current slab or corrupting existing allocations.
    TEST_F(ParserTest, RejectsUnrepresentableArenaAllocations)
    {
        ast::ASTArena Arena;
        const auto Saved = Arena.allocateString("before");
        constexpr auto Maximum = std::numeric_limits<std::size_t>::max();
        EXPECT_EQ(Arena.allocateRaw(1, Maximum), nullptr);
        EXPECT_EQ(Arena.allocateRaw(Maximum, 64), nullptr);
        EXPECT_EQ(Arena.allocateRaw(std::numeric_limits<std::ptrdiff_t>::max(), 128), nullptr);
        EXPECT_NE(Arena.allocateRaw(0, 0), nullptr);
        EXPECT_EQ(Arena.allocateString("after"), "after");
        EXPECT_EQ(Saved, "before");

        // Zero initial slab config clamps safely and oversized allocations keep existing slab space intact.
        ast::ASTArena ZeroInitArena(ast::ASTArenaConfig{0U, 64U, 2U});
        const std::string_view First = ZeroInitArena.allocateString("ok");
        EXPECT_EQ(First, "ok");
        void* Oversized = ZeroInitArena.allocateRaw(256U, 16U);
        ASSERT_NE(Oversized, nullptr);
        EXPECT_EQ(ZeroInitArena.allocateString("tail"), "tail");
        EXPECT_EQ(First, "ok");

        // FrontendContext clamps zeroed limits to their config.def minimums.
        const FrontendContext ClampedContext(Sources, DiagnosticEngine, core::FrontendConfigLimits{0U, 0U});
        EXPECT_GE(ClampedContext.limits().PreprocessorMaxNestingDepth, 1U);
        EXPECT_GE(ClampedContext.limits().ParserMaxRecursionDepth, 1U);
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

    // Missing opening delimiters report expected-token diagnostics without cascading bogus unclosed-delimiter errors, attributed local visibility reports invalid placement, and comptime base else-if recovers cleanly.
    TEST_F(ParserTest, MissingOpeningParensAttributedLocalVisibilityAndComptimeBaseElseIfRecoverCleanly)
    {
        for (const char* Source : {
                 "func f() -> void { if true {} }",
                 "func f() -> void { while true {} }",
                 "func f() -> void { switch x {} }",
                 "decorator[target = Func] D x: i32) -> i32 { return x; }",
                 "attribute A;",
             })
        {
            SCOPED_TRACE(Source);
            const auto Unit = parseSource(Source);
            EXPECT_FALSE(Unit.Succeeded);
            bool SawExpected = false;
            bool SawUnclosed = false;
            for (const core::Diagnostic& Entry : Diagnostics.diagnostics())
            {
                if (Entry.Kind == DiagnosticKind::ParserExpectedToken)
                {
                    SawExpected = true;
                }
                if (Entry.Kind == DiagnosticKind::ParserUnclosedDelimiter)
                {
                    SawUnclosed = true;
                }
            }
            EXPECT_TRUE(SawExpected);
            EXPECT_FALSE(SawUnclosed);
        }

        {
            const auto Unit = parseSource("func outer() -> void { #[inline] public func inner() -> void {} }");
            EXPECT_FALSE(Unit.Succeeded);
            ASSERT_FALSE(Diagnostics.diagnostics().empty());
            EXPECT_EQ(Diagnostics.diagnostics().front().Kind, DiagnosticKind::ParserInvalidModifier);
            const auto Formatted = core::DiagnosticFormatter{}.format(Diagnostics.diagnostics().front());
            EXPECT_NE(Formatted.Message.find("visibility modifier is not allowed on local function declaration"), std::string::npos);
        }

        {
            expectSingleDiagnostic("struct S : comptime if (A) B else if (C) D {}", DiagnosticKind::ParserInvalidSyntax);
        }
    }

    // Three-stage nested quote strips one '$' per replay stage ($$$(x) -> $$(x) -> $(x)), and TokenCursor::currentRaw() returns replayed identifier spellings.
    TEST_F(ParserTest, ReplaysThreeStageEscapedQuoteAndExposesReplayedIdentifierRawSpelling)
    {
        auto [Unit, Stage1] = parseQuoteSlot("quote[CodeKind.Expr] { quote[CodeKind.Expr] { quote[CodeKind.Expr] { $$$(x) } } }", ast::CodeSlotKind::Expr);
        ASSERT_TRUE(Stage1.Succeeded);
        const auto* MidQuote = ast::dynCast<ast::QuoteExpr>(Stage1.Expression);
        ASSERT_NE(MidQuote, nullptr);

        const ParsedCodeSlot Stage2 = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, MidQuote->Tokens, Unit.Source, MidQuote->getSourceRange());
        ASSERT_TRUE(Stage2.Succeeded);
        const auto* InnerQuote = ast::dynCast<ast::QuoteExpr>(Stage2.Expression);
        ASSERT_NE(InnerQuote, nullptr);
        ASSERT_EQ(InnerQuote->Tokens.size(), 1U);
        EXPECT_EQ(InnerQuote->Tokens[0].Kind, ast::QuoteTokenKind::Splice);

        const ParsedCodeSlot Stage3 = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, InnerQuote->Tokens, Unit.Source, InnerQuote->getSourceRange());
        ASSERT_TRUE(Stage3.Succeeded);
        EXPECT_EQ(ast::dumpExpr(*Stage3.Expression), "(Splice@3#0 (Id x))");

        // Replayed Identifier tokens report their interned spelling through currentRaw() / previousRaw().
        const ast::QuoteToken IdentTok = ast::QuoteToken::makeRaw({}, ast::QuoteRawToken{tokenizer::TokenKind::Identifier, tokenizer::Token::InvalidPrePruneOrdinal, Unit.Context.internName("alpha")});
        auto ReplayCursor = TokenCursor::fromQuoteTokens({&IdentTok, 1}, {}, 1U);
        EXPECT_EQ(ReplayCursor.currentRaw(), "alpha");
        ReplayCursor.advance();
        EXPECT_EQ(ReplayCursor.previousRaw(), "alpha");
    }
} // namespace ink::frontend::parser::test
