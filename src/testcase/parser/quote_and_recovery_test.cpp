#include "../core/support/environment_test_support.h"
#include "parser_test_support.h"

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
            EXPECT_TRUE(Slot.Params.Params[2].IsSplice);
            EXPECT_FALSE(Slot.Params.Params[2].IsSplicePackExpansion);
            EXPECT_TRUE(Slot.Params.Params[3].IsSplice);
            EXPECT_TRUE(Slot.Params.Params[3].IsSplicePackExpansion);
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
            EXPECT_EQ(Slot.TemplateParams[0].Name.Kind, ast::DeclNameKind::DynamicIdent);
            EXPECT_TRUE(Slot.TemplateParams[2].IsSplice);
            EXPECT_FALSE(Slot.TemplateParams[2].IsSplicePackExpansion);
            EXPECT_TRUE(Slot.TemplateParams[3].IsSplice);
            EXPECT_TRUE(Slot.TemplateParams[3].IsSplicePackExpansion);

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
            EXPECT_EQ(Slot.BaseItems[0].Kind, ast::BaseItemKind::BaseType);
            EXPECT_EQ(Slot.BaseItems[1].Kind, ast::BaseItemKind::ComptimeIf);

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
            EXPECT_EQ(ReplayLabeled->Label.DynamicIdent->SubstitutionIndex, 0U);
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
        const auto Lexed = tokenizer::tokenize(Context, Source);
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
        EXPECT_EQ(InnerQuote->Tokens[0].PrePruneOrdinal, FirstEscapedDollarOrdinal + 1U);
        EXPECT_EQ(InnerQuote->Tokens[2].Kind, ast::QuoteTokenKind::Substitution);
        EXPECT_FALSE(InnerQuote->Tokens[2].IsDynamicIdent);
        EXPECT_EQ(InnerQuote->Tokens[4].Kind, ast::QuoteTokenKind::Substitution);
        EXPECT_TRUE(InnerQuote->Tokens[4].IsDynamicIdent);

        const ParsedCodeSlot Stage2 = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, InnerQuote->Tokens, Unit.Source, InnerQuote->getSourceRange());
        ASSERT_TRUE(Stage2.Succeeded);
        EXPECT_EQ(Stage2.SubstitutionOwner, 2U);
        EXPECT_EQ(ast::dumpExpr(*Stage2.Expression), "(Bin + (Bin + (DynIdent@2#0 (Id x)) (Splice@1#0 (Id y))) (DynIdent@1#1 (Id z)))");

        const auto* OuterAdd = ast::cast<ast::BinaryExpr>(Stage2.Expression);
        const auto* InnerAdd = ast::cast<ast::BinaryExpr>(OuterAdd->Left);
        const auto* ReplayedDynX = ast::cast<ast::DynamicIdentExpr>(InnerAdd->Left);
        EXPECT_EQ(ReplayedDynX->KeywordTokenOrdinal, FirstEscapedDollarOrdinal + 1U);
        EXPECT_TRUE(ReplayedDynX->belongsToQuoteOwner(Stage2.SubstitutionOwner));
        EXPECT_EQ(ReplayedDynX->SubstitutionIndex, 0U);

        const auto* ReplayedSpliceY = ast::cast<ast::SpliceExpr>(InnerAdd->Right);
        EXPECT_TRUE(ReplayedSpliceY->belongsToQuoteOwner(Stage1.SubstitutionOwner));
        EXPECT_EQ(ReplayedSpliceY->SubstitutionIndex, 0U);

        const auto* ReplayedDynZ = ast::cast<ast::DynamicIdentExpr>(OuterAdd->Right);
        EXPECT_TRUE(ReplayedDynZ->belongsToQuoteOwner(Stage1.SubstitutionOwner));
        EXPECT_EQ(ReplayedDynZ->SubstitutionIndex, 1U);

        // Verify sentinel fallback when OpenPrePruneOrdinal would overflow or collide with InvalidPrePruneOrdinal.
        ast::QuoteToken SyntheticEscaped;
        SyntheticEscaped.Kind = ast::QuoteTokenKind::EscapedSpliceGroup;
        SyntheticEscaped.IsDynamicIdent = true;
        SyntheticEscaped.DollarCount = 2;
        SyntheticEscaped.OpenSpan = core::SourceRange::fromByteOffsets(0, 4);
        SyntheticEscaped.CloseSpan = core::SourceRange::fromByteOffsets(5, 6);
        SyntheticEscaped.OpenPrePruneOrdinal = tokenizer::Token::InvalidPrePruneOrdinal - 1U;
        SyntheticEscaped.ClosePrePruneOrdinal = 99U;
        ast::QuoteToken InnerIdent;
        InnerIdent.Kind = ast::QuoteTokenKind::RawToken;
        InnerIdent.Raw.Kind = tokenizer::TokenKind::Identifier;
        InnerIdent.Raw.Identifier = Unit.Context.internName("x");
        InnerIdent.Raw.Span = core::SourceRange::fromByteOffsets(4, 5);
        InnerIdent.Raw.PrePruneOrdinal = 50U;
        SyntheticEscaped.Children = std::span<const ast::QuoteToken>(&InnerIdent, 1);
        const ParsedCodeSlot OverflowSlot = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, std::span<const ast::QuoteToken>(&SyntheticEscaped, 1), Unit.Source, core::SourceRange::fromByteOffsets(0, 6));
        ASSERT_TRUE(OverflowSlot.Succeeded);
        const auto* OverflowDyn = ast::cast<ast::DynamicIdentExpr>(OverflowSlot.Expression);
        EXPECT_EQ(OverflowDyn->KeywordTokenOrdinal, tokenizer::Token::InvalidPrePruneOrdinal);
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

    // AST visitors, RTTI-free isa/dynCast/cast helpers, and ASTArena string/array ownership work cleanly across node families.
    TEST_F(ParserTest, SupportsVisitorsCastingAndArenaOwnership)
    {
        const auto Unit = parseSource("const A: i32 = 1 + 2;\nfunc f() -> void { switch (A) { case 1: { return; } } }\n");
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

    // Parser recursion limits observe both per-request FrontendContext::limits() and config.def environment defaults without breaking allocation.
    TEST_F(ParserTest, ObservesConfiguredRecursionLimitAndArenaSizing)
    {
        // Per-request FrontendContext::limits() overrides the recursion limit independently of process environment.
        core::FrontendConfigLimits TightLimits = Context.limits();
        TightLimits.ParserMaxRecursionDepth = 4;
        core::SourceManager LocalSources;
        core::DiagnosticEngine LocalDiagEngine;
        core::CollectingDiagnosticConsumer LocalConsumer;
        LocalDiagEngine.addConsumer(LocalConsumer);
        FrontendContext LocalContext(LocalSources, LocalDiagEngine, TightLimits);
        const auto Lexed = tokenizer::tokenize(LocalContext, "const V: i32 = ((((1))));");
        ASSERT_TRUE(Lexed.succeeded());
        const auto Preprocessed = preprocessor::preprocess(LocalContext, Lexed, PreprocessorEnv);
        ASSERT_TRUE(Preprocessed.succeeded());
        const ParsedUnit TightUnit = parse(LocalContext, Preprocessed);
        EXPECT_FALSE(TightUnit.Succeeded);
        bool FoundLimit = false;
        for (const core::Diagnostic& Entry : LocalConsumer.diagnostics())
        {
            if (Entry.Kind == DiagnosticKind::ParserNestingLimitExceeded)
            {
                FoundLimit = true;
                break;
            }
        }
        EXPECT_TRUE(FoundLimit);

        // Environment overrides still apply to freshly constructed FrontendContext instances and AST arena slabs.
        core::test::ScopedEnvironmentVariable RecursionLimit("INK_PARSER_MAX_RECURSION_DEPTH");
        core::test::ScopedEnvironmentVariable InitialSlab("INK_AST_ARENA_INITIAL_SLAB_BYTES");
        core::test::ScopedEnvironmentVariable MaxSlab("INK_AST_ARENA_MAX_SLAB_BYTES");
        core::test::ScopedEnvironmentVariable GrowthFactor("INK_AST_ARENA_SLAB_GROWTH_FACTOR");

        ASSERT_TRUE(RecursionLimit.set("32"));
        ASSERT_TRUE(InitialSlab.set("64"));
        ASSERT_TRUE(MaxSlab.set("128"));
        ASSERT_TRUE(GrowthFactor.set("0"));
        core::SourceManager EnvSources;
        core::DiagnosticEngine EnvDiagEngine;
        core::CollectingDiagnosticConsumer EnvConsumer;
        EnvDiagEngine.addConsumer(EnvConsumer);
        FrontendContext EnvContext(EnvSources, EnvDiagEngine);
        const auto EnvLexed = tokenizer::tokenize(EnvContext, "const V: i32 = ((((1))));");
        ASSERT_TRUE(EnvLexed.succeeded());
        const auto EnvPrep = preprocessor::preprocess(EnvContext, EnvLexed, PreprocessorEnv);
        ASSERT_TRUE(EnvPrep.succeeded());
        const ParsedUnit EnvUnit = parse(EnvContext, EnvPrep);
        EXPECT_TRUE(EnvUnit.Succeeded);
        EXPECT_TRUE(EnvConsumer.diagnostics().empty());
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
