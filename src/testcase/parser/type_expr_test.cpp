#include "../../lib/frontend/parser/token_cursor.h"
#include "parser_test_support.h"

#include <vector>

namespace ink::frontend::parser::test
{
    // Pointer and reference types preserve nested qualifiers, TypeHeadSegment splices, DynamicIdent member segments, function types, and parenthesized type expressions.
    TEST_F(ParserTest, ParsesPointerAndReferenceTypesWithConstQualifiers)
    {
        EXPECT_EQ(dumpTypeSource("*i32"), "(Pointer (NamedType i32))");
        EXPECT_EQ(dumpTypeSource("*const i32"), "(Pointer const (NamedType i32))");
        EXPECT_EQ(dumpTypeSource("&i32"), "(Reference (NamedType i32))");
        EXPECT_EQ(dumpTypeSource("&const *const i32"), "(Reference const (Pointer const (NamedType i32)))");
        EXPECT_EQ(dumpTypeSource("**const i32"), "(Pointer (Pointer const (NamedType i32)))");
        EXPECT_EQ(dumpTypeSource("func(&const T, *U) -> &R"), "(FuncType (Params ((Reference const (NamedType T))) ((Pointer (NamedType U)))) -> (Reference (NamedType R)))");
        EXPECT_EQ(dumpTypeSource("tuple[]"), "(NamedType tuple[])");
        EXPECT_EQ(dumpTypeSource("Tuple[i32, *Ts...]"), "(NamedType Tuple[(Id i32) (Expand (Unary * (Id Ts)))])");
        EXPECT_EQ(dumpTypeSource("Outer[T].Pack...[i][U]"), "(NamedType Outer[(Id T)] Pack...[(Id i)][(Id U)])");
        EXPECT_EQ(dumpTypeSource("$(container)[i32].$#(member)"), "(NamedType (Splice (Id container))[(Id i32)] (DynIdent (Id member)))");
        EXPECT_EQ(dumpTypeSource("#[abi(\"C\")] func(&const i32, Ts..., ...) -> *i32"), "(FuncType (Attr (Item (MetaPath abi) (Args (Str \"C\")))) (Params ((Reference const (NamedType i32))) ((NamedType Ts) ...) ...) -> (Pointer (NamedType i32)))");
        EXPECT_EQ(dumpTypeSource("(typeof(x))"), "(ParenType (Call (Id typeof) (Id x)))");

        // TypeMemberSegment rejects '$(...)' and FuncTypeParamList rejects leading bare '...'.
        expectHasDiagnostic("const V: Outer.$(bad);", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("const V: func(...) -> void;", DiagnosticKind::ParserInvalidSyntax);
    }

    // Function pointer spelling survives pointer, attributed, nested, and generic type expression contexts.
    TEST_F(ParserTest, PreservesFuncPtrTypeSpelling)
    {
        EXPECT_EQ(dumpTypeSource("func_ptr(i32) -> i32"), "(FuncType func_ptr (Params ((NamedType i32))) -> (NamedType i32))");
        EXPECT_EQ(dumpTypeSource("*#[abi(\"C\")] func_ptr(i32, ...) -> i32"), "(Pointer (FuncType (Attr (Item (MetaPath abi) (Args (Str \"C\")))) func_ptr (Params ((NamedType i32)) ...) -> (NamedType i32)))");
        EXPECT_EQ(dumpTypeSource("func_ptr(func() -> void) -> *func_ptr(Ts...) -> bool"), "(FuncType func_ptr (Params ((FuncType (Params) -> (NamedType void)))) -> (Pointer (FuncType func_ptr (Params ((NamedType Ts) ...)) -> (NamedType bool))))");
        EXPECT_EQ(dumpTypeSource("array[func_ptr() -> void, 1]"), "(NamedType array[(FuncTypeExpr (FuncType func_ptr (Params) -> (NamedType void))) (Int 1)])");
        EXPECT_EQ(dumpExprSource("func_ptr() -> void == func() -> void"), "(Bin == (FuncTypeExpr (FuncType func_ptr (Params) -> (NamedType void))) (FuncTypeExpr (FuncType (Params) -> (NamedType void))))");
        EXPECT_EQ(dumpExprSource("..func_ptr() -> void"), "(Range .. <none> (FuncTypeExpr (FuncType func_ptr (Params) -> (NamedType void))))");
    }

    // Member access supports '.', '->', and '?.' with OperatorSpan and DeclName (including DynamicIdent), while rejecting legacy tuple '.0' access and '$(...)' member names.
    TEST_F(ParserTest, ParsesDotArrowAndOptionalMemberAccesses)
    {
        EXPECT_EQ(dumpExprSource("p.field"), "(Member (Id p) field)");
        EXPECT_EQ(dumpExprSource("p->field"), "(ArrowMember (Id p) field)");
        EXPECT_EQ(dumpExprSource("p?.field"), "(OptMember (Id p) field)");
        EXPECT_EQ(dumpExprSource("p->$#(name)"), "(ArrowMember (Id p) (DynIdent (Id name)))");
        EXPECT_EQ(dumpExprSource("p->f[T](x)"), "(Call (Index (ArrowMember (Id p) f) [(Id T)]) (Id x))");
        EXPECT_EQ(dumpExprSource("get()?.items?.[index()]?.(arg()) orelse fallback()"), "(Bin orelse (OptCall (OptIndex (OptMember (Call (Id get)) items) [(Call (Id index))]) (Call (Id arg))) (Call (Id fallback)))");

        const auto Unit = parseSource("const V: i32 = p->field;");
        ASSERT_TRUE(Unit.Succeeded);
        const auto* Var = ast::cast<ast::VarDecl>(Unit.Root->Items[0]);
        const auto* Access = ast::cast<ast::MemberAccessExpr>(Var->Bindings[0].Init);
        EXPECT_EQ(Access->AccessKind, ast::MemberAccessKind::Arrow);
        EXPECT_EQ(Access->OpSpan.size(), 2U);

        // Legacy tuple dot-index access and '$(expr)' in member name position are rejected.
        expectHasDiagnostic("const V: i32 = t.0;", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("const V: i32 = t.0.1;", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("const V: i32 = p.$(bad);", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("const V: i32 = p->$(bad);", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("const V: i32 = p?.$(bad);", DiagnosticKind::ParserExpectedToken);
    }

    // Unary delete, placement new, forward, and consecutive prefix signs (--x, - -x, -(-x), a--b) preserve exact UnaryExpr nesting, OpSpan, and ParenExpr without parse-stage rejection.
    TEST_F(ParserTest, ParsesUnaryDeletePlacementNewAndConsecutivePrefixSigns)
    {
        EXPECT_EQ(dumpExprSource("delete p"), "(Unary delete (Id p))");
        EXPECT_EQ(dumpExprSource("..delete p"), "(Range .. <none> (Unary delete (Id p)))");
        EXPECT_EQ(dumpExprSource("new[&u.value] T(forward(v))"), "(New (At (Unary & (Member (Id u) value))) (NamedType T) (Forward (Id v)))");
        EXPECT_EQ(dumpExprSource("--x"), "(Unary - (Unary - (Id x)))");
        EXPECT_EQ(dumpExprSource("- -x"), "(Unary - (Unary - (Id x)))");
        EXPECT_EQ(dumpExprSource("-(-x)"), "(Unary - (Paren (Unary - (Id x))))");
        EXPECT_EQ(dumpExprSource("a--b"), "(Bin - (Id a) (Unary - (Id b)))");

        // Verify exact OpSpan adjacency vs non-adjacency on '--x' vs '- -x' and quote replay parity.
        const auto AdjUnit = parseSource("const V: i32 = --x;");
        ASSERT_TRUE(AdjUnit.Succeeded);
        const auto* OuterAdj = ast::cast<ast::UnaryExpr>(ast::cast<ast::VarDecl>(AdjUnit.Root->Items[0])->Bindings[0].Init);
        const auto* InnerAdj = ast::cast<ast::UnaryExpr>(OuterAdj->Operand);
        EXPECT_TRUE(TokenCursor::areAdjacent(OuterAdj->OpSpan, InnerAdj->OpSpan));

        const auto SpacedUnit = parseSource("const V: i32 = - -x;");
        ASSERT_TRUE(SpacedUnit.Succeeded);
        const auto* OuterSpaced = ast::cast<ast::UnaryExpr>(ast::cast<ast::VarDecl>(SpacedUnit.Root->Items[0])->Bindings[0].Init);
        const auto* InnerSpaced = ast::cast<ast::UnaryExpr>(OuterSpaced->Operand);
        EXPECT_FALSE(TokenCursor::areAdjacent(OuterSpaced->OpSpan, InnerSpaced->OpSpan));

        ast::ASTContext SlotContext;
        const auto [QuoteUnit, Slot] = replayQuoteBody(ast::CodeSlotKind::Expr, "--x", &SlotContext);
        ASSERT_TRUE(Slot.Succeeded);
        const auto* ReplayOuter = ast::cast<ast::UnaryExpr>(Slot.Expression);
        const auto* ReplayInner = ast::cast<ast::UnaryExpr>(ReplayOuter->Operand);
        EXPECT_TRUE(TokenCursor::areAdjacent(ReplayOuter->OpSpan, ReplayInner->OpSpan));
    }

    // Every unary operator starts a range endpoint, and replay preserves the full operator span including spaces before 'const'.
    TEST_F(ParserTest, PreservesUnaryOperatorsAndSpansAtRangeEndpoints)
    {
        struct UnaryOperator
        {
                const char* Text;
                ast::UnaryOpKind Op;
        };
        constexpr UnaryOperator Cases[] = {
            {"+", ast::UnaryOpKind::Plus},
            {"-", ast::UnaryOpKind::Minus},
            {"!", ast::UnaryOpKind::LogicalNot},
            {"~", ast::UnaryOpKind::BitNot},
            {"delete", ast::UnaryOpKind::Delete},
            {"&", ast::UnaryOpKind::AddressOf},
            {"*", ast::UnaryOpKind::Deref},
            {"* const", ast::UnaryOpKind::ConstPointer},
            {"& const", ast::UnaryOpKind::ConstReference},
        };
        for (const auto& [Text, Op] : Cases)
        {
            const std::string Body = std::string("..") + Text + " x";
            SCOPED_TRACE(Body);
            const auto [Quoted, Slot] = replayQuoteBody(ast::CodeSlotKind::Expr, Body);
            ASSERT_TRUE(Slot.Succeeded);
            const auto* Range = ast::dynCast<ast::RangeExpr>(Slot.Expression);
            ASSERT_NE(Range, nullptr);
            const auto* Unary = ast::dynCast<ast::UnaryExpr>(Range->End);
            ASSERT_NE(Unary, nullptr);
            EXPECT_EQ(Unary->Op, Op);
            ASSERT_NE(Quoted.SourceBuffer, nullptr);
            EXPECT_EQ(core::sourceTextInRange(Quoted.SourceBuffer->text(), Unary->OpSpan), Text);
            EXPECT_EQ(dumpExprSource(Body), ast::dumpExpr(*Range));
        }
        expectHasDiagnostic("const V: i32 = -const x;", DiagnosticKind::ParserExpectedToken);
    }

    // Operator precedence, associativity, !in / !is tokens, range boundaries, and non-associative comparison rejection match the grammar.
    TEST_F(ParserTest, EnforcesExpressionPrecedenceAndTokenizedNotInNotIs)
    {
        EXPECT_EQ(dumpExprSource("a || b && c == d orelse e..f | g ^ h & i << j + k * -l"), "(Bin orelse (Bin || (Id a) (Bin && (Id b) (Bin == (Id c) (Id d)))) (Range .. (Id e) (Bin | (Id f) (Bin ^ (Id g) (Bin & (Id h) (Bin << (Id i) (Bin + (Id j) (Bin * (Id k) (Unary - (Id l))))))))))");
        EXPECT_EQ(dumpExprSource("a orelse b orelse c"), "(Bin orelse (Id a) (Bin orelse (Id b) (Id c)))");
        EXPECT_EQ(dumpExprSource("x is Circle"), "(TypeTest is (Id x) (NamedType Circle))");
        EXPECT_EQ(dumpExprSource("x !is *Circle"), "(TypeTest !is (Id x) (Pointer (NamedType Circle)))");
        EXPECT_EQ(dumpExprSource("x !in maybeRange orelse 0..10"), "(Bin orelse (Bin !in (Id x) (Id maybeRange)) (Range .. (Int 0) (Int 10)))");
        EXPECT_EQ(dumpExprSource("a.. !in rs"), "(Bin !in (Range .. (Id a) <none>) (Id rs))");
        EXPECT_EQ(dumpExprSource("a.. !is Range"), "(TypeTest !is (Range .. (Id a) <none>) (NamedType Range))");

        // Non-associative chains and separated '! in' / '! is' are rejected.
        expectHasDiagnostic("const V: bool = a == b == c;", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("const V: i32 = a..b..c;", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("const V: bool = x ! in rs;", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("const V: bool = x ! is i32;", DiagnosticKind::ParserExpectedToken);
        expectHasDiagnostic("const V: i32 = x as i32;", DiagnosticKind::ParserExpectedToken);
    }

    // Direct parsing and quote replay agree on all binary operators, including precedence and right-associative orelse.
    TEST_F(ParserTest, PreservesArithmeticAssociativityAndComparisonOperatorsInDirectAndReplay)
    {
        struct Expression
        {
                const char* Text;
                const char* Dump;
        };
        constexpr Expression Cases[] = {
            {"a || b && c == d orelse e orelse f", "(Bin orelse (Bin || (Id a) (Bin && (Id b) (Bin == (Id c) (Id d)))) (Bin orelse (Id e) (Id f)))"},
            {"a | b ^ c & d << e + f * g", "(Bin | (Id a) (Bin ^ (Id b) (Bin & (Id c) (Bin << (Id d) (Bin + (Id e) (Bin * (Id f) (Id g)))))))"},
            {"+~a / b % c >> d << e", "(Bin << (Bin >> (Bin % (Bin / (Unary + (Unary ~ (Id a))) (Id b)) (Id c)) (Id d)) (Id e))"},
            {"a != !b", "(Bin != (Id a) (Unary ! (Id b)))"},
            {"a < b", "(Bin < (Id a) (Id b))"},
            {"a <= b + c", "(Bin <= (Id a) (Bin + (Id b) (Id c)))"},
            {"a > b", "(Bin > (Id a) (Id b))"},
            {"a - b >= c", "(Bin >= (Bin - (Id a) (Id b)) (Id c))"},
            {"a in b..=c", "(Bin in (Id a) (Range ..= (Id b) (Id c)))"},
            {"a !in b", "(Bin !in (Id a) (Id b))"},
            {"..comptime(x)", "(Range .. <none> (Comptime (Id x)))"},
        };
        for (const auto& [Text, Dump] : Cases)
        {
            SCOPED_TRACE(Text);
            EXPECT_EQ(dumpExprSource(Text), Dump);
            const auto [Quoted, Slot] = replayQuoteBody(ast::CodeSlotKind::Expr, Text);
            ASSERT_TRUE(Slot.Succeeded);
            ASSERT_NE(Slot.Expression, nullptr);
            EXPECT_EQ(ast::dumpExpr(*Slot.Expression), Dump);
        }
    }

    // Named arguments and named generic arguments support DynamicIdent labels, distinguish '$#(k) = v' from '$#(k) + 1' and '$#(k)...', reject positional args after named args, and reject '$(k) = v'.
    TEST_F(ParserTest, EnforcesNamedArgumentOrderingAndDynamicIdentLabels)
    {
        EXPECT_EQ(dumpExprSource("f($#(x) + 1, $#(xs)..., a = 1, $#(k) = 2)"), "(Call (Id f) (Bin + (DynIdent (Id x)) (Int 1)) (Expand (DynIdent (Id xs))) (NamedArg a (Int 1)) (NamedArg (DynIdent (Id k)) (Int 2)))");
        EXPECT_EQ(dumpTypeSource("Converter[i32, $#(outName) = optional[string],]"), "(NamedType Converter[(Id i32) (NamedArg (DynIdent (Id outName)) (Index (Id optional) [(Id string)]))])");
        EXPECT_EQ(dumpTypeSource("Box[$(T)..., $(U) + 1, $(Ps)...[0]]"), "(NamedType Box[(Expand (Splice (Id T))) (Bin + (Splice (Id U)) (Int 1)) (PackIndex (Splice (Id Ps)) (Int 0))])");

        expectHasDiagnostic("const V: i32 = f(a = 1, 2);", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("const V: i32 = f($(k) = 1);", DiagnosticKind::ParserUnclosedDelimiter);
        expectHasDiagnostic("var x: Box[K = i32, u8];", DiagnosticKind::ParserInvalidSyntax);
        expectHasDiagnostic("var x: Box[$(k) = i32];", DiagnosticKind::ParserUnclosedDelimiter);
    }

    // Optional generic and call argument lists replay the same labels, trailing commas, pack ordinals and ordering errors as direct syntax.
    TEST_F(ParserTest, PreservesArgumentListSemanticsThroughQuoteReplay)
    {
        const std::string Source = "f?.[xs..., label = 1,]?.(ys..., label = 2,)";
        const auto DirectDump = dumpExprSource(Source);
        const auto Unit = parseSource("const Q: T = quote { " + Source + " };");
        ASSERT_TRUE(Unit.Succeeded);
        const auto* Quote = ast::cast<ast::QuoteExpr>(ast::cast<ast::VarDecl>(Unit.Root->Items[0])->Bindings[0].Init);
        ast::ASTContext Replay;
        const auto Slot = parseCodeSlot(Context, Replay, ast::CodeSlotKind::Expr, Quote->Tokens, Unit.Source, Quote->getSourceRange());
        ASSERT_TRUE(Slot.Succeeded);
        EXPECT_EQ(ast::dumpExpr(*Slot.Expression), DirectDump);
        const auto* Call = ast::cast<ast::CallExpr>(Slot.Expression);
        const auto* Index = ast::cast<ast::SubscriptOrGenericExpr>(Call->Callee);
        EXPECT_TRUE(Call->IsOptional);
        EXPECT_TRUE(Index->IsOptional);
        ASSERT_EQ(Quote->Tokens.size(), 5U);

        auto CheckArgs = [](std::span<const ast::Argument> Args, const ast::QuoteToken& Group)
        {
            ASSERT_EQ(Args.size(), 2U);
            ASSERT_NE(Group.group(), nullptr);
            ASSERT_GT(Group.group()->Children.size(), 1U);
            ASSERT_NE(Group.group()->Children[1].raw(), nullptr);
            EXPECT_TRUE(Args[0].IsPackExpansion);
            EXPECT_NE(Args[0].EllipsisTokenOrdinal, tokenizer::Token::InvalidPrePruneOrdinal);
            EXPECT_EQ(Args[0].EllipsisTokenOrdinal, Group.group()->Children[1].raw()->PrePruneOrdinal);
            EXPECT_TRUE(Args[1].Label.has_value());
        };
        CheckArgs(Index->Args, Quote->Tokens[2]);
        CheckArgs(Call->Args, Quote->Tokens[4]);

        for (const std::string Bad : {"f[label = 1, 2]", "f(label = 1, 2)"})
        {
            SCOPED_TRACE(Bad);
            expectHasDiagnostic("const V: T = " + Bad + ";", DiagnosticKind::ParserInvalidSyntax);
            const auto [BadUnit, BadSlot] = replayQuoteBody(ast::CodeSlotKind::Expr, Bad, &Replay);
            EXPECT_FALSE(BadSlot.Succeeded);
            ASSERT_EQ(Diagnostics.diagnostics().size(), 1U);
            EXPECT_EQ(Diagnostics.diagnostics().front().Kind, DiagnosticKind::ParserInvalidSyntax);
        }
    }

    // IfExpr and ComptimeIfExpr support elif chains as well as nested else if / else comptime if expressions.
    TEST_F(ParserTest, ParsesIfExprElifChainsAndNestedElseIfExpressions)
    {
        EXPECT_EQ(dumpExprSource("if (a) 1 elif (b) 2 elif (c) 3 else 4"), "(IfExpr (Id a) (Int 1) elif (Id b) (Int 2) elif (Id c) (Int 3) (Int 4))");
        EXPECT_EQ(dumpExprSource("comptime if (A) 1 elif (B) 2 else 3"), "(ComptimeIfExpr (Id A) (Int 1) elif (Id B) (Int 2) (Int 3))");
        EXPECT_EQ(dumpExprSource("comptime if (c) a else if (d) b else e"), "(ComptimeIfExpr (Id c) (Id a) (IfExpr (Id d) (Id b) (Id e)))");
    }

    // LambdaExpr supports RefModifier captures/params, CaptureItem pack expansion, LambdaParam SpliceItem ($(p) and $(ps)...), DynamicIdent capture names, and records lambda introducer origin.
    TEST_F(ParserTest, ParsesLambdaCapturesSpliceParamsAndIntroducerOrigin)
    {
        EXPECT_EQ(dumpExprSource("#[inline] comptime lambda[&const self, &x, y = 1, xs..., $#(cap)](&a, &const b = 2, $(single), $(many)..., rest: Ts...) => a + b"), "(Lambda (Attr (Item (MetaPath inline))) comptime (Captures (const ref self) (ref x) (y = (Int 1)) (xs ...) ((DynIdent (Id cap)))) (Params (ref a) (const ref b = (Int 2)) (ParamSplice (Splice (Id single))) (ParamSplicePack (Splice (Id many))) (rest : (NamedType Ts) ...)) (Bin + (Id a) (Id b)))");

        const auto Unit = parseSource("const F: i32 = lambda[xs...]($(p), $(ps)...) => 0;");
        ASSERT_TRUE(Unit.Succeeded);
        const auto* Lambda = ast::cast<ast::LambdaExpr>(ast::cast<ast::VarDecl>(Unit.Root->Items[0])->Bindings[0].Init);
        EXPECT_EQ(Lambda->Introducer.Source, Unit.Source);
        EXPECT_NE(Lambda->Introducer.PrePruneOrdinal, tokenizer::Token::InvalidPrePruneOrdinal);
        ASSERT_TRUE(Lambda->Captures.has_value());
        ASSERT_EQ(Lambda->Captures->size(), 1U);
        EXPECT_TRUE((*Lambda->Captures)[0].IsPackExpansion);
        EXPECT_NE((*Lambda->Captures)[0].EllipsisTokenOrdinal, tokenizer::Token::InvalidPrePruneOrdinal);
        ASSERT_EQ(Lambda->Params.size(), 2U);
        ASSERT_NE(Lambda->Params[0].splice(), nullptr);
        EXPECT_FALSE(Lambda->Params[0].splice()->IsPackExpansion);
        ASSERT_NE(Lambda->Params[1].splice(), nullptr);
        EXPECT_TRUE(Lambda->Params[1].splice()->IsPackExpansion);
        EXPECT_NE(Lambda->Params[1].splice()->EllipsisTokenOrdinal, tokenizer::Token::InvalidPrePruneOrdinal);
        EXPECT_EQ(core::sourceTextInRange(Unit.SourceBuffer->text(), Lambda->Params[1].Introducer.Span), "$");
        EXPECT_EQ(core::sourceTextInRange(Unit.SourceBuffer->text(), Lambda->Params[1].Span), "$(ps)...");

        // Reference-modified lambda parameters cannot also carry an explicit ': Type' annotation.
        expectHasDiagnostic("const F: i32 = lambda(&x: i32) => x;", DiagnosticKind::ParserInvalidSyntax);
    }

    // Empty, singleton, repeat and spread forms distinguish parentheses, tuples, arrays, maps and unresolved spread collections.
    TEST_F(ParserTest, ParsesTuplesCollectionsAndSpreadItemOrdinals)
    {
        EXPECT_EQ(dumpExprSource("()"), "(Tuple)");
        EXPECT_EQ(dumpExprSource("(a)"), "(Paren (Id a))");
        EXPECT_EQ(dumpExprSource("(a,)"), "(Tuple (Id a))");
        EXPECT_EQ(dumpExprSource("(args...)"), "(Tuple (Expand (Id args)))");
        EXPECT_EQ(dumpExprSource("[]"), "(Array)");
        EXPECT_EQ(dumpExprSource("[:]"), "(Map)");
        EXPECT_EQ(dumpExprSource("[0; 10]"), "(ArrayRepeat (Int 0) (Int 10))");
        EXPECT_EQ(dumpExprSource("[1, a..., 2,]"), "(Array (Int 1) (Expand (Id a)) (Int 2))");
        EXPECT_EQ(dumpExprSource("[m1..., \"k\": 1, m2...,]"), "(Map (Expand (Id m1)) ((Str \"k\") : (Int 1)) (Expand (Id m2)))");
        EXPECT_EQ(dumpExprSource("[m1..., m2...]"), "(SpreadCollection (Id m1) (Id m2))");

        const auto Unit = parseSource("const V: i32 = [m1..., m2...];");
        ASSERT_TRUE(Unit.Succeeded);
        const auto* Spreads = ast::cast<ast::UnresolvedSpreadCollectionExpr>(ast::cast<ast::VarDecl>(Unit.Root->Items[0])->Bindings[0].Init);
        ASSERT_EQ(Spreads->Spreads.size(), 2U);
        EXPECT_NE(Spreads->Spreads[0].EllipsisTokenOrdinal, tokenizer::Token::InvalidPrePruneOrdinal);
        EXPECT_NE(Spreads->Spreads[1].EllipsisTokenOrdinal, tokenizer::Token::InvalidPrePruneOrdinal);
        EXPECT_LT(Spreads->Spreads[0].EllipsisTokenOrdinal, Spreads->Spreads[1].EllipsisTokenOrdinal);
    }

    // Spreads before and after the first ordinary element keep the original ellipsis indices across pruning and quote replay.
    TEST_F(ParserTest, PreservesPrePruneOrdinalsOfTupleArrayAndMapSpreads)
    {
        const std::string Body = "(xs..., [a..., 0, b...], [c..., 1: 2, d...], [e..., f...], ys...)";
        for (const bool Replay : {false, true})
        {
            SCOPED_TRACE(Replay);
            const std::string Source = "#if (false) const removed: T = 0; #endif\nconst V: T = " + (Replay ? "quote { " + Body + " }" : Body) + ";";
            const auto Lexed = frontend::test::tokenizeMemory(Context, Source);
            ASSERT_TRUE(Lexed.succeeded());
            std::vector<std::size_t> Indices;
            for (std::size_t Index = 0; Index < Lexed.tokens().size(); ++Index)
            {
                if (Lexed.tokens()[Index].is(tokenizer::TokenKind::Ellipsis))
                {
                    Indices.push_back(Index);
                }
            }
            ASSERT_EQ(Indices.size(), 8U);
            const auto Preprocessed = preprocessor::preprocess(Context, Lexed, PreprocessorEnv);
            ASSERT_TRUE(Preprocessed.succeeded());
            auto Unit = parse(Context, Preprocessed);
            ASSERT_TRUE(Unit.Succeeded);
            ASSERT_NE(Unit.Root, nullptr);
            ASSERT_EQ(Unit.Root->Items.size(), 1U);
            const auto* Var = ast::dynCast<ast::VarDecl>(Unit.Root->Items.front());
            ASSERT_NE(Var, nullptr);
            ASSERT_EQ(Var->Bindings.size(), 1U);
            const auto* Expr = Var->Bindings.front().Init;
            if (Replay)
            {
                const auto* Quote = ast::dynCast<ast::QuoteExpr>(Expr);
                ASSERT_NE(Quote, nullptr);
                const auto Slot = parseCodeSlot(Context, Unit.Context, ast::CodeSlotKind::Expr, Quote->Tokens, Unit.Source, Quote->getSourceRange());
                ASSERT_TRUE(Slot.Succeeded);
                Expr = Slot.Expression;
            }
            EXPECT_TRUE(Diagnostics.diagnostics().empty());
            const auto* Tuple = ast::dynCast<ast::TupleExpr>(Expr);
            ASSERT_NE(Tuple, nullptr);
            ASSERT_EQ(Tuple->Elements.size(), 5U);
            EXPECT_TRUE(Tuple->Elements.front().IsPackExpansion);
            EXPECT_EQ(Tuple->Elements.front().EllipsisTokenOrdinal, Indices[0]);
            EXPECT_TRUE(Tuple->Elements.back().IsPackExpansion);
            EXPECT_EQ(Tuple->Elements.back().EllipsisTokenOrdinal, Indices[7]);
            const auto* Array = ast::dynCast<ast::ArrayLiteralExpr>(Tuple->Elements[1].Value);
            ASSERT_NE(Array, nullptr);
            ASSERT_EQ(Array->Elements.size(), 3U);
            EXPECT_TRUE(Array->Elements[0].IsPackExpansion);
            EXPECT_EQ(Array->Elements[0].EllipsisTokenOrdinal, Indices[1]);
            EXPECT_FALSE(Array->Elements[1].IsPackExpansion);
            EXPECT_EQ(Array->Elements[1].EllipsisTokenOrdinal, tokenizer::Token::InvalidPrePruneOrdinal);
            EXPECT_TRUE(Array->Elements[2].IsPackExpansion);
            EXPECT_EQ(Array->Elements[2].EllipsisTokenOrdinal, Indices[2]);
            const auto* Map = ast::dynCast<ast::MapLiteralExpr>(Tuple->Elements[2].Value);
            ASSERT_NE(Map, nullptr);
            ASSERT_EQ(Map->Entries.size(), 3U);
            ASSERT_NE(Map->Entries[0].spread(), nullptr);
            EXPECT_EQ(Map->Entries[0].spread()->EllipsisTokenOrdinal, Indices[3]);
            EXPECT_NE(Map->Entries[1].keyValue(), nullptr);
            ASSERT_NE(Map->Entries[2].spread(), nullptr);
            EXPECT_EQ(Map->Entries[2].spread()->EllipsisTokenOrdinal, Indices[4]);
            const auto* Unresolved = ast::dynCast<ast::UnresolvedSpreadCollectionExpr>(Tuple->Elements[3].Value);
            ASSERT_NE(Unresolved, nullptr);
            ASSERT_EQ(Unresolved->Spreads.size(), 2U);
            EXPECT_EQ(Unresolved->Spreads[0].EllipsisTokenOrdinal, Indices[5]);
            EXPECT_EQ(Unresolved->Spreads[1].EllipsisTokenOrdinal, Indices[6]);
        }
    }

    // A bare key after a map entry retains an ErrorExpr value, the closing bracket and the next declaration in both parsing modes.
    TEST_F(ParserTest, RecoversMapEntryMissingColonOrSpreadInDirectAndReplay)
    {
        const std::string Body = "const m: T = [1: 2, 3]; func ok() -> void {}";
        const auto checkRecovery = [&](const ParsedUnit& Unit, std::span<const ast::Decl* const> Decls)
        {
            ASSERT_EQ(Diagnostics.diagnostics().size(), 1U);
            const auto& Entry = Diagnostics.diagnostics().front();
            ::ink::test::expectDiagnostic(Entry, DiagnosticKind::ParserExpectedToken);
            EXPECT_EQ(Entry.Source, Unit.Source);
            ASSERT_NE(Unit.SourceBuffer, nullptr);
            EXPECT_EQ(core::sourceTextInRange(Unit.SourceBuffer->text(), Entry.Span), "]");
            ASSERT_EQ(Decls.size(), 2U);
            const auto* Var = ast::dynCast<ast::VarDecl>(Decls.front());
            ASSERT_NE(Var, nullptr);
            ASSERT_EQ(Var->Bindings.size(), 1U);
            const auto* Map = ast::dynCast<ast::MapLiteralExpr>(Var->Bindings.front().Init);
            ASSERT_NE(Map, nullptr);
            ASSERT_EQ(Map->Entries.size(), 2U);
            const auto* Incomplete = Map->Entries.back().keyValue();
            ASSERT_NE(Incomplete, nullptr);
            ASSERT_TRUE(ast::isa<ast::ErrorExpr>(Incomplete->Value));
            EXPECT_EQ(Incomplete->Value->getSourceRange(), Entry.Span);
            EXPECT_EQ(ast::dumpExpr(*Map), "(Map ((Int 1) : (Int 2)) ((Int 3) : (ErrorExpr)))");
            const auto* Func = ast::dynCast<ast::FuncDecl>(Decls.back());
            ASSERT_NE(Func, nullptr);
            EXPECT_EQ(Unit.Context.nameText(Func->Name.identifier()), "ok");
        };
        const auto Unit = parseSource(Body);
        ASSERT_FALSE(Unit.Succeeded);
        ASSERT_NE(Unit.Root, nullptr);
        checkRecovery(Unit, Unit.Root->Items);
        const auto [Quoted, Slot] = replayQuoteBody(ast::CodeSlotKind::Decl, Body);
        ASSERT_FALSE(Slot.Succeeded);
        checkRecovery(Quoted, Slot.Decls);
    }

    // Super member/call expressions, inclusive and unbounded ranges, and expression-position '*const' / '&const' unary forms parse according to grammar and reject invalid tails.
    TEST_F(ParserTest, ParsesSuperExpressionsInclusiveUnboundedRangesAndExprConstPointerRef)
    {
        EXPECT_EQ(dumpExprSource("super.field"), "(SuperMember field)");
        EXPECT_EQ(dumpExprSource("super.$#(member)"), "(SuperMember (DynIdent (Id member)))");
        EXPECT_EQ(dumpExprSource("super(1, a = 2)"), "(SuperCall (Int 1) (NamedArg a (Int 2)))");
        expectHasDiagnostic("const V: i32 = super + 1;", DiagnosticKind::ParserExpectedToken);

        EXPECT_EQ(dumpExprSource(".."), "(Range .. <none> <none>)");
        EXPECT_EQ(dumpExprSource("..hi"), "(Range .. <none> (Id hi))");
        EXPECT_EQ(dumpExprSource("lo.."), "(Range .. (Id lo) <none>)");
        EXPECT_EQ(dumpExprSource("..=hi"), "(Range ..= <none> (Id hi))");
        EXPECT_EQ(dumpExprSource("lo..=hi"), "(Range ..= (Id lo) (Id hi))");
        expectHasDiagnostic("const V: i32 = ..=;", DiagnosticKind::ParserExpectedToken);

        EXPECT_EQ(dumpExprSource("*const i32"), "(Unary *const (Id i32))");
        EXPECT_EQ(dumpExprSource("&const i32"), "(Unary &const (Id i32))");
    }
} // namespace ink::frontend::parser::test
